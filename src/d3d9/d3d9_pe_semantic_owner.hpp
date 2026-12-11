#pragma once

#include "d3d9_pe_semantic_types.hpp"

namespace dxmt9::d3d9::pe {

// Native owner specs use one bounded friend seam to corrupt an existing
// locator entry.  It is intentionally not a production API: malformed-hit
// coverage must exercise the private relation without exposing raw storage.
struct PeSemanticOwnerTestAccess;

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues>
struct PeSemanticBatchStorage {
  static constexpr std::size_t pinIndexCapacity =
      std::bit_ceil(MaxPins * 4u < 8u ? 8u : MaxPins * 4u);
  std::array<PeSemanticRecordReceipt, MaxRecords> records{};
  std::array<PeSemanticPhysicalPin<D9CSurface, PeSemanticSurfaceIdentity>, MaxPins> surfaces{};
  std::array<PeSemanticPhysicalPin<D9CTexture, PeSemanticTextureIdentity>, MaxPins> textures{};
  std::array<PeSemanticPhysicalPin<D9CBuffer, PeSemanticBufferIdentity>, MaxPins> buffers{};
  std::array<PeSemanticPhysicalPin<D9CShader, PeSemanticShaderIdentity>, MaxPins> shaders{};
  std::array<PeSemanticPhysicalPin<D9CVertexDecl, PeSemanticDeclarationIdentity>, MaxPins>
      declarations{};
  std::array<PeSemanticPhysicalPin<D9CQuery, PeSemanticQueryIdentity>, MaxPins> queries{};
  // Each kind-local table is keyed by objectId.  The typed pin prefix is the
  // authority; a table entry is only a locator checked against that prefix.
  // There is intentionally no second exact-identity table whose consistency
  // could drift from this one.
  PeSemanticPinIndex<pinIndexCapacity> surfacePinIndex{};
  PeSemanticPinIndex<pinIndexCapacity> texturePinIndex{};
  PeSemanticPinIndex<pinIndexCapacity> bufferPinIndex{};
  PeSemanticPinIndex<pinIndexCapacity> shaderPinIndex{};
  PeSemanticPinIndex<pinIndexCapacity> declarationPinIndex{};
  PeSemanticPinIndex<pinIndexCapacity> queryPinIndex{};
  // Canonical D9C V2 role-layout backing.  These three regions are not a
  // seal-time rendering of the typed arenas above: admission writes each
  // accepted record's final wire record header, its final handle entries and
  // its fully serialized payload bytes here, at the exact in-role position the
  // sealed chunk gives them.  Sealing therefore finalizes a header and two
  // bounded table offsets instead of replaying every record.
  //
  // A sealed chunk places the payload at `WIRE_HEADER + records*RHS +
  // handles*HES`, which is unknown while records are admitted. The canonical
  // payload therefore lives in a physically separate fixed arena; this is
  // important because an ExactFixed destination may be the owner's `wire`
  // arena and may overlap the maximum-prefix staging address. Separating the
  // arenas makes retry/re-emission read-only with respect to canonical bytes.
  static constexpr std::size_t maxWireRecords = MaxRecords;
  // A record's wire handle table is bounded by the per-record emission dedup
  // frame, so this is the exact worst case rather than a guess.
  static constexpr std::size_t maxWireHandles = MaxRecords * 64u;
  static constexpr std::size_t wirePayloadBase =
      ((sizeof(D9CCommandChunkWireHeader) +
        maxWireRecords * sizeof(D9CCommandChunkWireRecordHeader) +
        maxWireHandles * sizeof(D9CCommandChunkWireHandleEntry) + 15u) /
       16u) *
      16u;
  // Generous, deliberately loose payload ceiling: every constant/UP byte, every
  // clear rectangle, every sparse row of all seventeen kinds, plus each
  // record's own fixed head, section table and alignment padding.
  static constexpr std::size_t maxWirePayloadBytes =
      MaxSemanticBytes + MaxRects * sizeof(D9CRect) + MaxSparseValues * 1024u +
      MaxRecords * (sizeof(D9CCommandChunkWireDrawHeader) +
                    D9C_COMMAND_CHUNK_SECTION_COUNT * sizeof(D9CCommandChunkWireSectionDesc) + 8u) +
      64u;
  static constexpr std::size_t maxWireBytes = wirePayloadBase + maxWirePayloadBytes;
  std::array<D9CCommandChunkWireRecordHeader, maxWireRecords> wireRecords{};
  std::array<D9CCommandChunkWireHandleEntry, maxWireHandles> wireHandles{};
  // Lazily allocated on first non-shared-ring fallback so normal SharedCommandRing
  // devices never fault tens of MB of 32-bit WoW64 VA.
  mutable std::unique_ptr<std::byte[]> canonicalPayload{};
  mutable std::unique_ptr<std::byte[]> wire{};

  std::byte* ensureCanonicalPayload() const noexcept {
    if (!canonicalPayload) {
      canonicalPayload.reset(new (std::nothrow) std::byte[maxWirePayloadBytes]);
    }
    return canonicalPayload.get();
  }

  std::byte* ensureWire() const noexcept {
    if (!wire) {
      wire.reset(new (std::nothrow) std::byte[maxWireBytes]);
    }
    return wire.get();
  }
};

// The template capacities make overflow tests cheap while the defaults cover
// the ordinary bounded recorder chunk. Typed pins retain ownership and
// occurrence-qualified locators drive direct canonical binding emission;
// scalar rows and variable tails serialize directly into canonicalPayload.
template <std::size_t MaxRecords = 64u, std::size_t MaxPins = 256u,
          std::size_t MaxSemanticBytes = 1u << 20u, std::size_t MaxRects = 1024u,
          std::size_t MaxSparseValues = 2048u,
          typename LedgerAccess = dxmt9::core::ScopedCopyMaterializationLedgerAccess>
class PeSemanticBatchOwner final {
  friend struct PeSemanticOwnerTestAccess;

public:
  static_assert(MaxPins <= static_cast<std::size_t>(kPeSemanticNoSlot));

  enum class AdmissionFailure : std::uint8_t {
    None,
    Unavailable,
    Capacity,
    Malformed,
    Header,
    Fixed,
    DirectPins,
    Sparse,
    SparseSchema,
    SparseArena,
    SparseTextures,
    SparseStreams,
    SparseShaders,
    SparseVertexInputs,
    SparseIndexBuffers,
    SparseRenderTargets,
    SparseDepthStencils,
    VariablePayload,
    EmissionMetrics,
    Settlement,
  };

  using Storage =
      PeSemanticBatchStorage<MaxRecords, MaxPins, MaxSemanticBytes, MaxRects, MaxSparseValues>;
  using EmissionHandleContext = PeSemanticEmissionHandleContext;
  static constexpr std::size_t maxRecords = MaxRecords;
  static constexpr std::size_t maxPins = MaxPins;
  static constexpr std::size_t maxSemanticBytes = MaxSemanticBytes;
  static constexpr std::size_t storageBytes = sizeof(Storage);
  static constexpr std::size_t warmRetainerCapacity =
      MaxPins >= 256u
          ? std::max<std::size_t>(MaxPins * (D3D9PePendingCommandRetainer::kWarmEpochs + 2u), 8192u)
          : MaxPins * (D3D9PePendingCommandRetainer::kWarmEpochs + 2u);

  // Native tests use this tag to exercise the unavailable-owner contract
  // deterministically, without depending on host memory pressure.
  struct FailConstructionForTesting {};
  // Native tests use this tag to reach the otherwise impractical bounded
  // generation-wrap path without adding a production clock or counter.
  struct PinIndexGenerationForTesting {
    std::uint32_t value = 1u;
  };

  PeSemanticBatchOwner() noexcept
      : storage_(new (std::nothrow) Storage{}), retainer_(warmRetainerCapacity) {
    // Publish readiness only after both bounded heap storage and every
    // retainer reserve have completed successfully.  Neither admission nor
    // rollback needs to allocate after this point.
    ready_ = storage_ != nullptr && retainer_.constructionSucceeded();
  }
  explicit PeSemanticBatchOwner(FailConstructionForTesting) noexcept
      : storage_(new (std::nothrow) Storage{}),
        retainer_(MaxPins, D3D9PePendingCommandRetainer::ConstructionMode::FailForTesting) {}
  explicit PeSemanticBatchOwner(PinIndexGenerationForTesting testing) noexcept
      : storage_(new (std::nothrow) Storage{}), retainer_(warmRetainerCapacity) {
    pinIndexGeneration_ = testing.value == 0u ? 1u : testing.value;
    ready_ = storage_ != nullptr && retainer_.constructionSucceeded();
  }
  PeSemanticBatchOwner(const PeSemanticBatchOwner&) = delete;
  PeSemanticBatchOwner& operator=(const PeSemanticBatchOwner&) = delete;
  ~PeSemanticBatchOwner() { releaseLedgerRetention(); }

  bool constructionSucceeded() const noexcept { return ready_; }
  AdmissionFailure lastAdmissionFailure() const noexcept { return lastAdmissionFailure_; }

  // Set once, after the cold diagnostics owner has been constructed.  The
  // pointer is nullable and is not consulted unless the explicit phase
  // observer is enabled, leaving the default owner transaction unchanged.
  void setPhaseObserver(PeSemanticOwnerPhaseObserver* observer) noexcept {
    phaseObserver_ = observer;
  }

private:
  template <typename Prepared>
  bool proveEmissionCapacity(Prepared& witness, std::size_t payloadBytes, std::size_t handleCount,
                             std::size_t semanticBytes) const noexcept {
    if (!ready_ || recordCount_ >= MaxRecords || !witness.rule || payloadBytes == 0u ||
        semanticBytes > MaxSemanticBytes - semanticBytes_) {
      return false;
    }
    std::size_t aligned = 0u;
    if (!alignEmission(emissionPayloadBytes_, witness.rule->payloadAlignment, aligned) ||
        payloadBytes > std::numeric_limits<std::size_t>::max() - aligned ||
        handleCount > std::numeric_limits<std::size_t>::max() - emissionHandleCount_) {
      return false;
    }
    const auto nextPayload = aligned + payloadBytes;
    const auto nextHandles = emissionHandleCount_ + handleCount;
    if (nextPayload > std::numeric_limits<std::uint32_t>::max() ||
        nextHandles > std::numeric_limits<std::uint32_t>::max() ||
        !fitsStagedWire(nextHandles, nextPayload)) {
      return false;
    }
    const auto layout = planExactCommandChunkLayout(static_cast<std::uint32_t>(recordCount_ + 1u),
                                                    static_cast<std::uint32_t>(nextHandles),
                                                    static_cast<std::uint32_t>(nextPayload));
    if (!layout.valid() || layout.totalBytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES) {
      return false;
    }
    if (directSlotBase_ != nullptr && recordCount_ > 0u &&
        payloadFirstTotalBytes(recordCount_ + 1u, nextHandles, nextPayload) > directSlotCapacity_) {
      return false;
    }
    witness.payloadOffset = aligned;
    witness.nextEmissionPayloadBytes = nextPayload;
    witness.nextEmissionHandleCount = nextHandles;
    witness.wireBytes = layout.totalBytes;
    return true;
  }

  // Pure CapacityPre proof over an already-planned record.  It also publishes
  // the exact emission frontier it computed, so the transactional append and
  // its settlement never realign or re-plan the same layout.
  template <bool UseLayoutQuota, std::size_t IdentityCapacity, typename AdmissionPlanT>
  bool proveCapacity(
      PeSemanticPreparedRecordT<IdentityCapacity, AdmissionPlanT>& witness) const noexcept {
    const auto& plan = witness.plan;
    const auto& quota = [&]() noexcept -> const auto& {
      if constexpr (UseLayoutQuota)
        return witness.sparseLayout.quotaDeltas;
      else
        return plan.sparseCounts;
    }();
    if (!ready_ || !plan.valid || (UseLayoutQuota && !witness.sparseLayout.valid) ||
        recordCount_ >= MaxRecords || !witness.rule || plan.payloadBytes == 0u)
      return false;
    const auto quotaFits = [&]() noexcept {
      if constexpr (UseLayoutQuota) {
        return forEachPreparedSparseQuota(
            witness.sparseLayout, [&](std::size_t i, std::uint32_t count) noexcept {
              return count <= MaxSparseValues - sparseCounts_.values[i];
            });
      } else {
        for (std::size_t i = 0u; i < quota.size(); ++i) {
          if (quota[i] > MaxSparseValues - sparseCounts_.values[i]) return false;
        }
        return true;
      }
    };
    if (!quotaFits()) return false;
    if (plan.rectCount > MaxRects - rectCount_ ||
        plan.semanticBytes > MaxSemanticBytes - semanticBytes_)
      return false;
    const auto fitsPins = [](std::size_t used, std::size_t add) noexcept {
      return add <= MaxPins - used;
    };
    if (!fitsPins(surfaceCount_, witness.retentionDeltas[0]) ||
        !fitsPins(textureCount_, witness.retentionDeltas[1]) ||
        !fitsPins(bufferCount_, witness.retentionDeltas[2]) ||
        !fitsPins(shaderCount_, witness.retentionDeltas[3]) ||
        !fitsPins(declarationCount_, witness.retentionDeltas[4]) ||
        !fitsPins(queryCount_, witness.retentionDeltas[5]))
      return false;
    return proveAggregateRetentionCapacity(witness) &&
           proveEmissionCapacity(witness, plan.payloadBytes, plan.handleCount, plan.semanticBytes);
  }

  template <std::size_t IdentityCapacity, typename AdmissionPlanT>
  bool proveAggregateRetentionCapacity(
      const PeSemanticPreparedRecordT<IdentityCapacity, AdmissionPlanT>& witness) const noexcept {
    // Deltas are a disjoint partition of the bounded identity witness. Their
    // sum is a safe upper bound: some new current-chunk pins are already warm.
    // Ordinary records need no second identity walk or retainer hash lookup.
    std::size_t upperBound = 0u;
    for (const auto delta : witness.retentionDeltas)
      upperBound += delta;
    if (retainer_.hasHeadroom(upperBound, warmRetainerCapacity)) return true;
    if (!retainer_.hasHeadroom(0u, warmRetainerCapacity)) return false;

    // Only a near-ceiling record needs exact warm membership. Consume the
    // existing unique identity table rather than materializing/deduplicating
    // another candidate list. This query neither refreshes an epoch nor
    // consumes the unique-acquisition fault point.
    const auto headroom = warmRetainerCapacity - retainer_.size();
    std::size_t novel = 0u;
    for (std::size_t i = 0u; i < witness.identityWitness.count; ++i) {
      const auto& entry = witness.identityWitness.entries[i];
      std::size_t currentCount = 0u;
      switch (entry.identity.kind) {
        case D9C_CHUNK_HANDLE_KIND_SURFACE:
          currentCount = surfaceCount_;
          break;
        case D9C_CHUNK_HANDLE_KIND_TEXTURE:
          currentCount = textureCount_;
          break;
        case D9C_CHUNK_HANDLE_KIND_BUFFER:
          currentCount = bufferCount_;
          break;
        case D9C_CHUNK_HANDLE_KIND_SHADER:
          currentCount = shaderCount_;
          break;
        case D9C_CHUNK_HANDLE_KIND_VERTEX_DECL:
          currentCount = declarationCount_;
          break;
        case D9C_CHUNK_HANDLE_KIND_QUERY:
          currentCount = queryCount_;
          break;
        default:
          return false;
      }
      if (entry.pin < currentCount) continue;
      if (!retainer_.containsWireObject(entry.identity.kind, entry.object) && ++novel > headroom)
        return false;
    }
    return true;
  }

  // Fold one record's identity dedup into the owner's retention question.  It
  // runs once per newly seen identity, and rejects a generation or pointer
  // alias of an already-pinned object exactly where the old separate retention
  // walk did.
  template <std::size_t IdentityCapacity, typename AdmissionPlanT>
  bool accumulateRetentionDelta(
      const PeWireObjectRef& ref, std::size_t pinKind,
      PeSemanticPreparedRecordT<IdentityCapacity, AdmissionPlanT>& witness,
      std::size_t identityOrdinal) const noexcept {
    auto& out = witness.retentionDeltas;
    bool existing = false;
    std::size_t currentCount = 0u;
    std::size_t existingPin = 0u;
    switch (pinKind) {
      case 0u:
        if (!findOrValidateExistingPin(storage_->surfacePinIndex, storage_->surfaces, surfaceCount_,
                                       ref.identity, ref.object, existing, existingPin))
          return false;
        currentCount = surfaceCount_;
        break;
      case 1u:
        if (!findOrValidateExistingPin(storage_->texturePinIndex, storage_->textures, textureCount_,
                                       ref.identity, ref.object, existing, existingPin))
          return false;
        currentCount = textureCount_;
        break;
      case 2u:
        if (!findOrValidateExistingPin(storage_->bufferPinIndex, storage_->buffers, bufferCount_,
                                       ref.identity, ref.object, existing, existingPin))
          return false;
        currentCount = bufferCount_;
        break;
      case 3u:
        if (!findOrValidateExistingPin(storage_->shaderPinIndex, storage_->shaders, shaderCount_,
                                       ref.identity, ref.object, existing, existingPin))
          return false;
        currentCount = shaderCount_;
        break;
      case 4u:
        if (!findOrValidateExistingPin(storage_->declarationPinIndex, storage_->declarations,
                                       declarationCount_, ref.identity, ref.object, existing,
                                       existingPin))
          return false;
        currentCount = declarationCount_;
        break;
      case 5u:
        if (!findOrValidateExistingPin(storage_->queryPinIndex, storage_->queries, queryCount_,
                                       ref.identity, ref.object, existing, existingPin))
          return false;
        currentCount = queryCount_;
        break;
      default:
        return false;
    }
    const auto pin = existing ? existingPin : currentCount + out[pinKind];
    if (!existing) {
      if (out[pinKind] == std::numeric_limits<std::uint32_t>::max()) return false;
      ++out[pinKind];
    }
    return witness.identityWitness.setPin(identityOrdinal, static_cast<std::uint32_t>(pin));
  }

public:
  template <std::size_t IdentityCapacity, typename AdmissionPlanT>
  PeSemanticAdmissionOutcome prepareAdmission(
      const PeSemanticSparsePlanRecordInput& input,
      PeSemanticPreparedRecordT<IdentityCapacity, AdmissionPlanT>& witness) const noexcept {
    // The compact planner owns the complete layout reset.  Keep the outer
    // witness invalid for early unavailable/malformed exits without clearing
    // the planner's 17-entry quota/scalar product twice.
    witness.resetForCompactAdmission();
    witness.plan = {};
    if (!ready_) return PeSemanticAdmissionOutcome::Unavailable;
    if (input.access == nullptr || input.sparsePlan == nullptr)
      return PeSemanticAdmissionOutcome::Malformed;
    PeSemanticAdmissionOutcome outcome = PeSemanticAdmissionOutcome::Malformed;
    const bool qualified = input.sparsePlan->withQualifiedSources(
        *input.access, [&](const SparseStatePlan::QualifiedSources& sources) noexcept {
          if (sources.destination.chunkContextFinalized == false || sources.source.fullSnapshot ||
              sources.source.draw.recordType != input.recordType)
            return;
          outcome = prepareAdmissionQualified(input, witness, sources);
        });
    return qualified ? outcome : PeSemanticAdmissionOutcome::Malformed;
  }

private:
  // A call-local authority for the source and destination facts proven by the
  // append-owned preparation pass. The type and constructor stay private, so
  // producers can provide inputs but cannot mint an unchecked append
  // authority. The witness pointer binds its logical quota deltas and
  // original frontiers, the source pointer binds that exact input, and the
  // owner pointer binds the destination. None is copied into a second
  // authority table; the token never escapes this synchronous append.
  class PreparedAppendAuthority {
  public:
    PreparedAppendAuthority(const PreparedAppendAuthority&) = delete;
    PreparedAppendAuthority& operator=(const PreparedAppendAuthority&) = delete;

  private:
    friend class PeSemanticBatchOwner;
    template <PeSemanticOwnedRecordInputLike Input>
    PreparedAppendAuthority(const void* prepared, const PeSemanticBatchOwner& owner,
                            const Input& input) noexcept
        : prepared_(prepared), owner_(&owner) {
      if constexpr (PeSemanticSparsePlanInputLike<Input>) sourceInput_ = &input;
    }

    bool binds(const auto& prepared, const PeSemanticBatchOwner& owner) const noexcept {
      return prepared_ == &prepared && owner_ == &owner &&
             prepared.admissibleAt(owner.recordCount_, owner.emissionHandleCount_,
                                   owner.emissionPayloadBytes_);
    }

    bool bindsSource(const PeSemanticSparsePlanRecordInput& input, const auto& prepared,
                     const PeSemanticBatchOwner& owner) const noexcept {
      return sourceInput_ == &input && binds(prepared, owner);
    }

    const void* prepared_ = nullptr;
    const PeSemanticBatchOwner* owner_ = nullptr;
    const PeSemanticSparsePlanRecordInput* sourceInput_ = nullptr;
  };

  // A binding mapping validated by the compact writer. Only the private
  // qualified consumer below can consume this token; generic pinPrepared()
  // remains fully checked for all other callers.
  template <typename Object, typename Identity>
  class QualifiedBinding {
  private:
    friend class PeSemanticBatchOwner;

    QualifiedBinding() noexcept = default;

    QualifiedBinding(Object* object, const D9CWireObjectIdentity& identity, std::uint32_t pin,
                     std::uint32_t wire) noexcept
        : object_(object), identity_(identity), pin_(pin), wire_(wire) {}

    Object* object_ = nullptr;
    D9CWireObjectIdentity identity_{};
    std::uint32_t pin_ = kPeSemanticNoSlot;
    std::uint32_t wire_ = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
  };

  template <std::size_t IdentityCapacity, typename AdmissionPlanT>
  PeSemanticAdmissionOutcome prepareAdmissionQualified(
      const PeSemanticSparsePlanRecordInput& input,
      PeSemanticPreparedRecordT<IdentityCapacity, AdmissionPlanT>& witness,
      const SparseStatePlan::QualifiedSources& sources) const noexcept {
    const auto& sourceFacts = sources.source;
    const auto& destinationFacts = sources.destination;
    witness.producer = input.producer;
    witness.rule = recordRule(input.recordType);
    const auto* policy = peSemanticProducerPolicy(input.recordType);
    witness.producerMatchesRecordType = policy != nullptr && policy->kind == input.producer;
    witness.constantProducer = false;
    witness.upProducer = false;
    if (!isPeSemanticSparseProducer(input.producer) ||
        !detail::preparePeSemanticSparsePlanLayout(sourceFacts, destinationFacts,
                                                   witness.sparseLayout)) {
      return PeSemanticAdmissionOutcome::Malformed;
    }
    witness.plan.recordType = input.recordType;
    witness.plan.payloadBytes = witness.sparseLayout.payloadBytes;
    witness.plan.semanticBytes = witness.sparseLayout.semanticDelta;
    if constexpr (std::is_same_v<AdmissionPlanT, PeSemanticAdmissionPlan>) {
      witness.plan.sparseCounts = witness.sparseLayout.quotaDeltas;
    }

    auto& identities = witness.identityWitness;
    const auto retain = [&](const PeWireObjectRef& ref, std::uint32_t kind, std::size_t pinKind,
                            PeSemanticBindingLocator& locator, std::size_t occurrence) noexcept {
      bool newlyRetained = false;
      std::size_t mappingOrdinal = 0u;
      if (!identities.addWire(ref, kind, newlyRetained, &mappingOrdinal)) return false;
      if (newlyRetained) {
        if constexpr (std::is_same_v<AdmissionPlanT, PeSemanticAdmissionPlan>) {
          // Inspection only. Production is bounded by the identity witness
          // and needs neither this summary nor another six-counter product.
          if (witness.plan.uniquePinCounts[pinKind] == std::numeric_limits<std::uint32_t>::max())
            return false;
          ++witness.plan.uniquePinCounts[pinKind];
        }
        if (!accumulateRetentionDelta(ref, pinKind, witness, mappingOrdinal)) return false;
      }
      locator = {
          .mappingOrdinal = ref.object == nullptr ? kPeSemanticNoSlot
                                                  : static_cast<std::uint32_t>(mappingOrdinal),
          .occurrence = static_cast<std::uint32_t>(occurrence),
          .wireValid = true,
          .hasPin = ref.object != nullptr,
      };
      return true;
    };
    const auto beginFamily = [&](std::size_t family, std::size_t count) noexcept {
      if (family >= witness.bindingOccurrences.ranges.size() ||
          count > std::numeric_limits<std::uint32_t>::max() ||
          count > witness.bindingOccurrences.values.size() - witness.bindingOccurrences.count)
        return false;
      witness.bindingOccurrences.ranges[family] = {
          .offset = static_cast<std::uint32_t>(witness.bindingOccurrences.count),
          .count = static_cast<std::uint32_t>(count),
      };
      return true;
    };
    // The prepared layout already qualified these seven mask-derived counts
    // while proving the payload shape. Reuse that witness for occurrence
    // ranges so admission and emission share one bounded count authority.
    const auto& quota = witness.sparseLayout.quotaDeltas;
    bool sourcesValid = false;
    const auto& shadow = sources.shadow;
    const auto& bindings = sources.bindings;
    const bool borrowed = [&]() noexcept {
      const auto renderStateCount =
          sourceFacts.fullSnapshot ? shadow.renderStateShadowTyped().size()
                                   : sourceFacts.pendingDelta.pendingRenderStatesTyped().size();
      const auto tssCount = sourceFacts.fullSnapshot
                                ? shadow.tssShadowTyped().size()
                                : sourceFacts.pendingDelta.pendingTssTyped().size();
      const auto samplerStateCount =
          sourceFacts.fullSnapshot ? shadow.samplerStateShadowTyped().size()
                                   : sourceFacts.pendingDelta.pendingSamplerStatesTyped().size();
      const auto transformCount = sourceFacts.fullSnapshot
                                      ? shadow.transformShadowTyped().size()
                                      : sourceFacts.pendingDelta.pendingTransformsTyped().size();
      if (renderStateCount != sourceFacts.renderStateCount ||
          tssCount != sourceFacts.textureStageStateCount ||
          samplerStateCount != sourceFacts.samplerStateCount ||
          transformCount != sourceFacts.transformCount ||
          (sourceFacts.textureMask & ~((1u << D9C_DRAW_PACKET_MAX_TEXTURES) - 1u)) != 0u ||
          (destinationFacts.streamMask & ~((1u << D9C_DRAW_PACKET_MAX_STREAMS) - 1u)) != 0u ||
          (sourceFacts.shaderMask & ~3u) != 0u ||
          (sourceFacts.renderTargetMask & ~((1u << D9C_DRAW_PACKET_MAX_RENDER_TARGETS) - 1u)) !=
              0u ||
          (sourceFacts.clipPlaneMask & ~0x3fu) != 0u ||
          (sourceFacts.lightMask & ~((1u << D9C_DRAW_PACKET_MAX_LIGHTS) - 1u)) != 0u ||
          (sourceFacts.lightEnableMask & ~((1u << D9C_DRAW_PACKET_MAX_LIGHTS) - 1u)) != 0u)
        return false;
      bool ok = true;
      const auto add = [&](const PeWireObjectRef& ref, std::uint32_t kind, std::size_t pinKind,
                           std::size_t family, std::size_t occurrence) noexcept {
        if (!ok) return;
        auto& locator = witness.bindingOccurrences
                            .values[witness.bindingOccurrences.ranges[family].offset + occurrence];
        ok = retain(ref, kind, pinKind, locator, occurrence);
      };
      if (!beginFamily(0u, quota[kTextures])) return false;
      std::size_t occurrence = 0u;
      if (!forEachSetBitAscending(
              sourceFacts.textureMask & ((1u << D9C_DRAW_PACKET_MAX_TEXTURES) - 1u),
              [&](std::uint32_t slot) noexcept {
                add(bindings.textures[slot], D9C_CHUNK_HANDLE_KIND_TEXTURE, 1u, 0u, occurrence++);
                return ok;
              }))
        return false;
      if (!ok) return false;
      witness.bindingOccurrences.count += occurrence;
      if (!beginFamily(1u, quota[kStreams])) return false;
      occurrence = 0u;
      if (!forEachSetBitAscending(
              destinationFacts.streamMask & ((1u << D9C_DRAW_PACKET_MAX_STREAMS) - 1u),
              [&](std::uint32_t slot) noexcept {
                add(bindings.streams[slot].buffer, D9C_CHUNK_HANDLE_KIND_BUFFER, 2u, 1u,
                    occurrence++);
                return ok;
              }))
        return false;
      if (!ok) return false;
      witness.bindingOccurrences.count += occurrence;
      if (!beginFamily(2u, quota[kShaders])) return false;
      occurrence = 0u;
      if ((sourceFacts.shaderMask & 1u) != 0u)
        add(bindings.vs, D9C_CHUNK_HANDLE_KIND_SHADER, 3u, 2u, occurrence++);
      if ((sourceFacts.shaderMask & 2u) != 0u)
        add(bindings.ps, D9C_CHUNK_HANDLE_KIND_SHADER, 3u, 2u, occurrence++);
      if (!ok) return false;
      witness.bindingOccurrences.count += occurrence;
      if (!beginFamily(3u, sourceFacts.vertexInput ? 1u : 0u)) return false;
      occurrence = 0u;
      if (sourceFacts.vertexInput) {
        const PeWireObjectRef ref =
            sourceFacts.vertexInputKind == D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION
                ? static_cast<const PeWireObjectRef&>(bindings.vdecl)
                : PeWireObjectRef{};
        add(ref, D9C_CHUNK_HANDLE_KIND_VERTEX_DECL, 4u, 3u, occurrence++);
      }
      if (!ok) return false;
      witness.bindingOccurrences.count += occurrence;
      if (!beginFamily(4u, destinationFacts.indexBuffer ? 1u : 0u)) return false;
      occurrence = 0u;
      if (destinationFacts.indexBuffer)
        add(bindings.indexBuffer, D9C_CHUNK_HANDLE_KIND_BUFFER, 2u, 4u, occurrence++);
      if (!ok) return false;
      witness.bindingOccurrences.count += occurrence;
      if (!beginFamily(5u, quota[kRenderTargets])) return false;
      occurrence = 0u;
      if (!forEachSetBitAscending(
              sourceFacts.renderTargetMask & ((1u << D9C_DRAW_PACKET_MAX_RENDER_TARGETS) - 1u),
              [&](std::uint32_t slot) noexcept {
                add(bindings.renderTargets[slot], D9C_CHUNK_HANDLE_KIND_SURFACE, 0u, 5u,
                    occurrence++);
                return ok;
              }))
        return false;
      if (!ok) return false;
      witness.bindingOccurrences.count += occurrence;
      if (!beginFamily(6u, sourceFacts.depthStencil ? 1u : 0u)) return false;
      occurrence = 0u;
      if (sourceFacts.depthStencil)
        add(bindings.depthStencil, D9C_CHUNK_HANDLE_KIND_SURFACE, 0u, 6u, occurrence++);
      if (!ok) return false;
      witness.bindingOccurrences.count += occurrence;
      sourcesValid = true;
      return true;
    }();
    if (!borrowed || !sourcesValid ||
        !detail::checkedSizeToU32(identities.wireCount, witness.plan.handleCount)) {
      return PeSemanticAdmissionOutcome::Malformed;
    }
    witness.plan.valid = true;
    witness.recordCount = recordCount_;
    witness.emissionHandleCount = emissionHandleCount_;
    witness.emissionPayloadBytes = emissionPayloadBytes_;
    if (!proveCapacity<true>(witness)) return PeSemanticAdmissionOutcome::Capacity;
    witness.admissible = true;
    return PeSemanticAdmissionOutcome::Admissible;
  }

public:
  // Observation-only preparation. One pass over the immutable input answers
  // layout, retention deltas, and exact emission frontier.
  template <std::size_t IdentityCapacity, typename AdmissionPlanT, PeSemanticRecordInputLike Input>
  PeSemanticAdmissionOutcome prepareAdmission(
      const Input& input,
      PeSemanticPreparedRecordT<IdentityCapacity, AdmissionPlanT>& witness) const noexcept {
    witness.resetForAdmission();
    if (!ready_) {
      witness.plan = {};
      return PeSemanticAdmissionOutcome::Unavailable;
    }
    if (!validPeSemanticInput(input)) {
      witness.plan = {};
      return PeSemanticAdmissionOutcome::Malformed;
    }
    const auto& staged = stagedPeSemanticInput(input);
    witness.producer = staged.producer;
    witness.rule = recordRule(peSemanticRecordType(input));
    const auto* policy = peSemanticProducerPolicy(peSemanticRecordType(input));
    witness.producerMatchesRecordType = policy != nullptr && policy->kind == staged.producer;
    witness.constantProducer = isPeSemanticConstantProducer(staged.producer);
    witness.upProducer = isPeSemanticUpProducer(staged.producer);
    if (!planPeSemanticAdmissionWith<std::is_same_v<AdmissionPlanT, PeSemanticAdmissionPlan>>(
            input, witness.plan,
            [&](const PeWireObjectRef& ref, std::size_t pinKind,
                std::size_t identityOrdinal) noexcept {
              return accumulateRetentionDelta(ref, pinKind, witness, identityOrdinal);
            },
            nullptr, &witness.sparseLayout, &witness.bindingOccurrences,
            &witness.identityWitness)) {
      return PeSemanticAdmissionOutcome::Malformed;
    }
    witness.recordCount = recordCount_;
    witness.emissionHandleCount = emissionHandleCount_;
    witness.emissionPayloadBytes = emissionPayloadBytes_;
    if (!proveCapacity<false>(witness)) return PeSemanticAdmissionOutcome::Capacity;
    witness.admissible = true;
    return PeSemanticAdmissionOutcome::Admissible;
  }

  template <PeSemanticProducerKind Producer>
  PeSemanticAdmissionOutcome prepareAdmission(
      const PeSemanticTypedConstantInput<Producer>& input,
      PeSemanticPreparedConstantRecord& witness) const noexcept {
    return prepareAdmission(input.asConstant(), witness);
  }

  PeSemanticAdmissionOutcome prepareAdmission(
      const PeSemanticConstantRecordInput& input,
      PeSemanticPreparedConstantRecord& witness) const noexcept {
    witness = {};
    if (!ready_) return PeSemanticAdmissionOutcome::Unavailable;
    std::size_t payloadBytes = 0u;
    if (!detail::checkedSizeAdd(sizeof(D9CCommandChunkWireSetConst), input.constantBytes.size(),
                                payloadBytes)) {
      return PeSemanticAdmissionOutcome::Malformed;
    }
    witness.producer = input.producer;
    witness.recordType = input.recordType;
    witness.rule = recordRule(input.recordType);
    const auto* policy = peSemanticProducerPolicy(input.recordType);
    witness.producerMatchesRecordType = policy != nullptr && policy->kind == input.producer;
    witness.payloadBytes = payloadBytes;
    witness.semanticBytes = input.constantBytes.size();
    witness.recordCount = recordCount_;
    witness.emissionHandleCount = emissionHandleCount_;
    witness.emissionPayloadBytes = emissionPayloadBytes_;
    if (!proveEmissionCapacity(witness, payloadBytes, 0u, witness.semanticBytes)) {
      return PeSemanticAdmissionOutcome::Capacity;
    }
    witness.admissible = true;
    return PeSemanticAdmissionOutcome::Admissible;
  }

  // A typed adapter used by producer-family call sites. It intentionally
  // aliases admission rather than exposing the owner internals to producers.
  template <PeSemanticRecordInputLike Input>
  bool appendOwnedRecord(const Input& input) noexcept {
    return admit(input);
  }

  template <PeSemanticProducerKind Producer>
  bool appendOwnedRecord(const PeSemanticTypedConstantInput<Producer>& input) noexcept {
    return admit(input);
  }

  bool appendOwnedRecord(const PeSemanticConstantRecordInput& input) noexcept {
    return admit(input);
  }

private:
  template <std::size_t IdentityCapacity, typename AdmissionPlanT>
  static std::uint32_t preparedRecordType(
      const PeSemanticPreparedRecordT<IdentityCapacity, AdmissionPlanT>& prepared) noexcept {
    return prepared.plan.recordType;
  }
  static std::uint32_t preparedRecordType(
      const PeSemanticPreparedConstantRecord& prepared) noexcept {
    return prepared.recordType;
  }

  // Owner-local implementation. The pure facts and qualified deltas never
  // leave tryAppendOwnedRecord(), so there is no caller-visible TOCTOU seam.
  template <bool Observe, bool NarrowConstantRollback = false, PeSemanticOwnedRecordInputLike Input,
            typename Prepared, typename Commit>
    requires std::is_nothrow_invocable_r_v<bool, Commit&>
  bool appendPreparedRecord(const Input& input, const Prepared& prepared,
                            Commit&& commit) noexcept {
    static_assert(!NarrowConstantRollback ||
                  (!Observe && PeSemanticConstantInputLike<Input> &&
                   std::is_same_v<Prepared, PeSemanticPreparedConstantRecord>));
    const auto runPhase = [&](PeSemanticOwnerPhase phase, auto&& operation) noexcept {
      if constexpr (Observe) {
        auto scope = phaseObserver_->child(phase);
        return operation();
      } else {
        return operation();
      }
    };
    const auto rollbackPhase = [&](const auto& checkpoint) noexcept {
      if constexpr (Observe) {
        auto scope = phaseObserver_->child(PeSemanticOwnerPhase::Rollback);
        rollback(checkpoint);
      } else {
        rollback(checkpoint);
      }
    };
    return recordAdmission([&]() noexcept {
      lastAdmissionFailure_ = AdmissionFailure::None;
      if (!ready_) {
        lastAdmissionFailure_ = AdmissionFailure::Unavailable;
        return false;
      }
      if (prepared.producer != peSemanticProducer(input) ||
          preparedRecordType(prepared) != peSemanticRecordType(input) ||
          !prepared.admissibleAt(recordCount_, emissionHandleCount_, emissionPayloadBytes_)) {
        lastAdmissionFailure_ = AdmissionFailure::Header;
        return false;
      }
      const auto checkpoint = [&]() noexcept {
        if constexpr (NarrowConstantRollback)
          return checkpointConstantState();
        else
          return checkpointState();
      }();
      if constexpr (!NarrowConstantRollback) retainedCheckpoint_ = checkpoint.retained;
      if (!validAdmissionHeader(input, prepared)) {
        lastAdmissionFailure_ = AdmissionFailure::Header;
        rollbackPhase(checkpoint);
        return false;
      }
      // Issue the destination-bound authority only after the append-owned
      // source proof and envelope validation. Compact staging has no
      // retain/callback frontier, so no source mutation can intervene before
      // writer entry; writeSparsePlanPayload() still performs fresh source
      // qualification before reading payloads. No public operation accepts
      // this token, and it never crosses the settlement callback.
      const PreparedAppendAuthority authority(&prepared, *this, input);
      using Staging = std::conditional_t<
          PeSemanticConstantInputLike<Input>, PeSemanticConstantRecordStaging,
          std::conditional_t<PeSemanticSparsePlanInputLike<Input>,
                             PeSemanticSparsePlanRecordStaging, PeSemanticRecordSlot>>;
      Staging slot;
      if (!runPhase(PeSemanticOwnerPhase::FixedDirectPinCopy, [&]() noexcept {
            return copyPreparedFixedAndDirect(input, slot, prepared, authority);
          })) {
        rollbackPhase(checkpoint);
        return false;
      }
      // Values are staged only for this synchronous transaction. Once the
      // canonical roles are written, retain only the compact receipt below.
      if (!runPhase(PeSemanticOwnerPhase::SparseVariableCopy, [&]() noexcept {
            return copyPreparedSparseAndVariable(input, slot, prepared, authority);
          })) {
        if (lastAdmissionFailure_ == AdmissionFailure::None)
          lastAdmissionFailure_ = AdmissionFailure::Sparse;
        rollbackPhase(checkpoint);
        return false;
      }
      if (!runPhase(PeSemanticOwnerPhase::CanonicalMaterializationMetrics, [&]() noexcept {
            return materializePreparedCanonicalRecord(input, slot, prepared, authority) &&
                   cacheEmissionMetrics(prepared, authority);
          })) {
        if (lastAdmissionFailure_ == AdmissionFailure::None)
          lastAdmissionFailure_ = AdmissionFailure::EmissionMetrics;
        rollbackPhase(checkpoint);
        return false;
      }
      storage_->records[recordCount_] = {
          .producer = peSemanticProducer(input),
          .recordType = peSemanticRecordType(input),
          .recordFlags =
              [&]() noexcept {
                if constexpr (PeSemanticSparsePlanInputLike<Input>)
                  return input.recordFlags;
                else
                  return stagedPeSemanticInput(input).recordFlags;
              }(),
          .sourceOrdinal = peSemanticSourceOrdinal(input),
          .recordOrdinal = peSemanticRecordOrdinal(input),
      };
      ++recordCount_;
      auto&& callback = commit;
      const bool settled = [&]() noexcept {
        if constexpr (Observe) {
          auto settlement = phaseObserver_->beginSettlement(peSemanticOwnerSettlementFamily(input));
          return callback();
        } else {
          return callback();
        }
      }();
      if (!settled) {
        lastAdmissionFailure_ = AdmissionFailure::Settlement;
        rollbackPhase(checkpoint);
        return false;
      }
      lastSourceOrdinal_ = peSemanticSourceOrdinal(input);
      lastRecordOrdinal_ = peSemanticRecordOrdinal(input);
      return true;
    });
  }

public:
  // The producer settlement callback runs while the admission checkpoint is
  // still live, so any settlement failure rolls back atomically without
  // adding checkpoint state to the small owner shell.
  template <PeSemanticOwnedRecordInputLike Input, typename Commit>
    requires std::is_nothrow_invocable_r_v<bool, Commit&>
  bool tryAppendOwnedRecord(const Input& input, Commit&& commit) noexcept {
    if (phaseObserver_) {
      return tryAppendOwnedRecordObserved(input, std::forward<Commit>(commit));
    }
    return tryAppendOwnedRecordUnobserved(input, std::forward<Commit>(commit));
  }

  // The concrete operation can only validate the pending ticket and clear one
  // constant shadow. It has no owner or callback access, so the unobserved
  // path can checkpoint only constant admission effects. Arbitrary callbacks
  // still enter tryAppendOwnedRecord() and retain the full checkpoint.
  bool tryAppendConstantRecord(const PeSemanticConstantRecordInput& input,
                               PeSemanticConstantSettlement& settlement) noexcept {
    if (phaseObserver_)
      return tryAppendOwnedRecordObserved(input, [&]() noexcept {
        return settlement.settle(input.producer, input.setConst, input.constantBytes);
      });
    return tryAppendConstantRecordUnobserved(input, settlement);
  }

  bool hasPhaseObserver() const noexcept { return phaseObserver_ != nullptr; }

#include "d3d9_pe_semantic_direct_draw.inc.hpp"

  template <typename Commit>
    requires std::is_nothrow_invocable_r_v<bool, Commit&>
  bool tryAppendSparseStatePlan(const RecorderLockCapability& access, const SparseStatePlan& plan,
                                PeSemanticProducerKind producer, std::uint32_t recordType,
                                std::uint32_t recordFlags, std::uint64_t sourceOrdinal,
                                std::uint64_t recordOrdinal, Commit&& commit) noexcept {
    const PeSemanticSparsePlanRecordInput input{
        .access = &access,
        .sparsePlan = &plan,
        .producer = producer,
        .recordType = recordType,
        .recordFlags = recordFlags,
        .sourceOrdinal = sourceOrdinal,
        .recordOrdinal = recordOrdinal,
    };
    return tryAppendOwnedRecord(input, std::forward<Commit>(commit));
  }

private:
  // Keep the input-specific witness frame below the family dispatch. PE32
  // otherwise merges the generic/plan witness into that dispatcher and probes
  // more than one stack page even for a narrow constant record.
  template <PeSemanticOwnedRecordInputLike Input, typename Commit>
    requires std::is_nothrow_invocable_r_v<bool, Commit&>
  __attribute__((noinline)) bool tryAppendOwnedRecordUnobserved(const Input& input,
                                                                Commit&& commit) noexcept {
    using Prepared =
        std::conditional_t<PeSemanticConstantInputLike<Input>, PeSemanticPreparedConstantRecord,
                           std::conditional_t<PeSemanticSparsePlanInputLike<Input>,
                                              PeSemanticProductionCompactPreparedRecord,
                                              PeSemanticProductionPreparedRecord>>;
    Prepared prepared;
    switch (prepareAdmission(input, prepared)) {
      case PeSemanticAdmissionOutcome::Admissible:
        break;
      case PeSemanticAdmissionOutcome::Unavailable:
        lastAdmissionFailure_ = AdmissionFailure::Unavailable;
        return false;
      case PeSemanticAdmissionOutcome::Malformed:
        lastAdmissionFailure_ = AdmissionFailure::Malformed;
        return false;
      case PeSemanticAdmissionOutcome::Capacity:
        lastAdmissionFailure_ = AdmissionFailure::Capacity;
        return false;
    }
    return appendPreparedRecord<false>(input, prepared, std::forward<Commit>(commit));
  }

  __attribute__((noinline)) bool tryAppendConstantRecordUnobserved(
      const PeSemanticConstantRecordInput& input,
      PeSemanticConstantSettlement& settlement) noexcept {
    PeSemanticPreparedConstantRecord prepared;
    switch (prepareAdmission(input, prepared)) {
      case PeSemanticAdmissionOutcome::Admissible:
        break;
      case PeSemanticAdmissionOutcome::Unavailable:
        lastAdmissionFailure_ = AdmissionFailure::Unavailable;
        return false;
      case PeSemanticAdmissionOutcome::Malformed:
        lastAdmissionFailure_ = AdmissionFailure::Malformed;
        return false;
      case PeSemanticAdmissionOutcome::Capacity:
        lastAdmissionFailure_ = AdmissionFailure::Capacity;
        return false;
    }
    return appendPreparedRecord<false, true>(input, prepared, [&]() noexcept {
      return settlement.settle(input.producer, input.setConst, input.constantBytes);
    });
  }

  static PeSemanticOwnerOutcome phaseOutcome(AdmissionFailure failure) noexcept {
    switch (failure) {
      case AdmissionFailure::Unavailable:
        return PeSemanticOwnerOutcome::Unavailable;
      case AdmissionFailure::Capacity:
        return PeSemanticOwnerOutcome::Capacity;
      case AdmissionFailure::Malformed:
        return PeSemanticOwnerOutcome::Malformed;
      case AdmissionFailure::Header:
        return PeSemanticOwnerOutcome::Header;
      case AdmissionFailure::Fixed:
        return PeSemanticOwnerOutcome::Fixed;
      case AdmissionFailure::DirectPins:
        return PeSemanticOwnerOutcome::DirectPins;
      case AdmissionFailure::Sparse:
      case AdmissionFailure::SparseSchema:
      case AdmissionFailure::SparseArena:
      case AdmissionFailure::SparseTextures:
      case AdmissionFailure::SparseStreams:
      case AdmissionFailure::SparseShaders:
      case AdmissionFailure::SparseVertexInputs:
      case AdmissionFailure::SparseIndexBuffers:
      case AdmissionFailure::SparseRenderTargets:
      case AdmissionFailure::SparseDepthStencils:
        return PeSemanticOwnerOutcome::Sparse;
      case AdmissionFailure::VariablePayload:
        return PeSemanticOwnerOutcome::VariablePayload;
      case AdmissionFailure::EmissionMetrics:
        return PeSemanticOwnerOutcome::EmissionMetrics;
      case AdmissionFailure::Settlement:
        return PeSemanticOwnerOutcome::Settlement;
      case AdmissionFailure::None:
        break;
    }
    return PeSemanticOwnerOutcome::Other;
  }

  template <PeSemanticOwnedRecordInputLike Input, typename Commit>
    requires std::is_nothrow_invocable_r_v<bool, Commit&>
  __attribute__((noinline)) bool tryAppendOwnedRecordObserved(const Input& input,
                                                              Commit&& commit) noexcept {
    auto parent = phaseObserver_->beginAppend();
    using Prepared =
        std::conditional_t<PeSemanticConstantInputLike<Input>, PeSemanticPreparedConstantRecord,
                           std::conditional_t<PeSemanticSparsePlanInputLike<Input>,
                                              PeSemanticProductionCompactPreparedRecord,
                                              PeSemanticProductionPreparedRecord>>;
    Prepared prepared;
    PeSemanticAdmissionOutcome outcome;
    PeSemanticOwnerAdmissionDistribution distribution{};
    bool measured = false;
    {
      auto phase = phaseObserver_->child(PeSemanticOwnerPhase::PrepareAdmission);
      outcome = prepareAdmission(input, prepared);
    }
    if (parent.sampled() && outcome == PeSemanticAdmissionOutcome::Admissible) {
      measured = detail::reconstructPeSemanticOwnerAdmission(input, prepared, distribution);
      if constexpr (PeSemanticSparsePlanInputLike<Input>) {
        static_assert(kSectionRules.size() ==
                      PeSemanticOwnerCompactLayoutMetric::kSectionKindCount);
        static_assert([] {
          for (std::size_t i = 0u; i < kSectionRules.size(); ++i) {
            for (std::size_t j = i + 1u; j < kSectionRules.size(); ++j) {
              if (kSectionRules[i].kind == kSectionRules[j].kind) return false;
            }
          }
          return true;
        }());
        const auto& layout = prepared.sparseLayout;
        phaseObserver_->recordCompactLayoutDistribution(
            std::span<const PeSemanticPreparedSection>(layout.sections), layout.sectionCount,
            std::span<const SectionRule>(kSectionRules));
      }
    }
    if (outcome != PeSemanticAdmissionOutcome::Admissible) {
      switch (outcome) {
        case PeSemanticAdmissionOutcome::Unavailable:
          lastAdmissionFailure_ = AdmissionFailure::Unavailable;
          break;
        case PeSemanticAdmissionOutcome::Malformed:
          lastAdmissionFailure_ = AdmissionFailure::Malformed;
          break;
        case PeSemanticAdmissionOutcome::Capacity:
          lastAdmissionFailure_ = AdmissionFailure::Capacity;
          break;
        case PeSemanticAdmissionOutcome::Admissible:
          break;
      }
      phaseObserver_->recordOutcome(phaseOutcome(lastAdmissionFailure_));
      phaseObserver_->recordAdmissionAttempt(peSemanticOwnerAdmissionFamily(input),
                                             parent.sampled(), false, false, false);
      return false;
    }
    const bool accepted = appendPreparedRecord<true>(input, prepared, std::forward<Commit>(commit));
    phaseObserver_->recordOutcome(accepted ? PeSemanticOwnerOutcome::Accepted
                                           : phaseOutcome(lastAdmissionFailure_));
    phaseObserver_->recordAdmissionAttempt(peSemanticOwnerAdmissionFamily(input), parent.sampled(),
                                           true, accepted, measured);
    if (parent.sampled() && measured) {
      phaseObserver_->recordAdmissionDistribution(peSemanticOwnerAdmissionFamily(input),
                                                  distribution);
    }
    return accepted;
  }

public:
  // Compatibility adapter for existing cold/oracle callers.
  template <PeSemanticRecordInputLike Input, typename Commit>
    requires std::is_nothrow_invocable_r_v<bool, Commit&>
  bool appendOwnedRecord(const Input& input, Commit&& commit) noexcept {
    return tryAppendOwnedRecord(input, std::forward<Commit>(commit));
  }

  template <PeSemanticProducerKind Producer, typename Commit>
    requires std::is_nothrow_invocable_r_v<bool, Commit&>
  bool appendOwnedRecord(const PeSemanticTypedConstantInput<Producer>& input,
                         Commit&& commit) noexcept {
    return tryAppendOwnedRecord(input.asConstant(), std::forward<Commit>(commit));
  }

  template <typename Commit>
    requires std::is_nothrow_invocable_r_v<bool, Commit&>
  bool appendOwnedRecord(const PeSemanticConstantRecordInput& input, Commit&& commit) noexcept {
    return tryAppendOwnedRecord(input, std::forward<Commit>(commit));
  }

  template <typename Visit>
    requires std::is_nothrow_invocable_r_v<bool, Visit&, PeSemanticProducerKind,
                                           const PeSemanticRecordReceipt&>
  bool visitOwnedRecords(Visit&& visit) const noexcept {
    if (!ready_ || recordCount_ == 0u) return false;
    auto&& visitor = visit;
    for (std::size_t i = 0u; i < recordCount_; ++i) {
      if (!visitor(storage_->records[i].producer, storage_->records[i])) return false;
    }
    return true;
  }

  // Admission is atomic.  Every counter and every typed pin is restored when
  // any validation, arena, or retain operation fails.
  template <PeSemanticRecordInputLike Input>
  bool admit(const Input& input) noexcept {
    // Keep the test/oracle entry point on the same prepared production path.
    // There is no second legacy materialization route to drift from the
    // canonical role bytes emitted by ExactFixed.
    return tryAppendOwnedRecord(input, []() noexcept { return true; });
  }

  template <PeSemanticProducerKind Producer>
  bool admit(const PeSemanticTypedConstantInput<Producer>& input) noexcept {
    return tryAppendOwnedRecord(input.asConstant(), []() noexcept { return true; });
  }

  bool admit(const PeSemanticConstantRecordInput& input) noexcept {
    return tryAppendOwnedRecord(input, []() noexcept { return true; });
  }

  // Destructive reset used by Reset/teardown/discard. It drops both current
  // and warm retainer pins; successful chunk settlement uses settle() so the
  // legacy warm-pin epoch optimization remains intact.
  void reset() noexcept {
    retainer_.clear();
    clearChunkState();
  }

  // Successful settlement closes one chunk and clears per-chunk arenas so a
  // later chunk reacquires its own slots; the retainer index refreshes warm
  // entries without another AddRef. Mid-frame flushes can pass
  // `advanceRetainerEpoch == false` to keep the warm set live until Present
  // unless headroom drops below a single chunk's worst-case retention delta.
  bool hasPresent() const noexcept { return hasPresent_; }
  bool hasReadback() const noexcept { return hasReadback_; }
  bool hasPresentOrReadback() const noexcept { return hasPresent_ || hasReadback_; }
  bool hasQueryIssue() const noexcept { return hasQueryIssue_; }

  bool willAdvanceRetainerEpoch(bool advanceRetainerEpoch) const noexcept {
    constexpr std::size_t kMidFrameReserveHeadroom =
        MaxPins * 6u < warmRetainerCapacity ? MaxPins * 6u : MaxPins;
    return advanceRetainerEpoch ||
           !retainer_.hasHeadroom(kMidFrameReserveHeadroom, warmRetainerCapacity);
  }

  bool settle(bool advanceRetainerEpoch = true) noexcept {
    if (phaseObserver_) return settleObserved(advanceRetainerEpoch);
    return settleUnobserved(advanceRetainerEpoch);
  }

  template <bool Observe>
  bool settleBody(bool advanceRetainerEpoch) noexcept {
    constexpr std::size_t kMidFrameReserveHeadroom =
        MaxPins * 6u < warmRetainerCapacity ? MaxPins * 6u : MaxPins;
    const bool doAdvanceEpoch =
        advanceRetainerEpoch ||
        !retainer_.hasHeadroom(kMidFrameReserveHeadroom, warmRetainerCapacity);
    if constexpr (Observe) {
      auto settlePhase = phaseObserver_->beginOperation(PeSemanticOwnerPhase::SettleClear);
      if (!ready_ || recordCount_ == 0u) return false;
      if (doAdvanceEpoch) {
        if (settlePhase.sampled()) {
          // The snapshots are cold and sit outside the child timer.  The
          // unsampled branch below contains no snapshot construction at all.
          const auto retainerBefore = retainer_.epochSnapshot();
          {
            auto retainerPhase = phaseObserver_->child(PeSemanticOwnerPhase::SettleRetainerEpoch);
            retainer_.endEpoch();
          }
          const auto retainerAfter = retainer_.epochSnapshot();
          phaseObserver_->recordRetainerEpoch(retainerBefore, retainerAfter);
        } else {
          auto retainerPhase = phaseObserver_->child(PeSemanticOwnerPhase::SettleRetainerEpoch);
          retainer_.endEpoch();
        }
      }
      {
        auto ownerResetPhase = phaseObserver_->child(PeSemanticOwnerPhase::SettleOwnerReset);
        clearChunkState();
      }
      ++settledChunks_;
      return true;
    }
    if (!ready_ || recordCount_ == 0u) return false;
    if (doAdvanceEpoch) {
      retainer_.endEpoch();
    }
    clearChunkState();
    ++settledChunks_;
    return true;
  }

  bool settleObserved(bool advanceRetainerEpoch = true) noexcept {
    return settleBody<true>(advanceRetainerEpoch);
  }
  bool settleUnobserved(bool advanceRetainerEpoch = true) noexcept {
    return settleBody<false>(advanceRetainerEpoch);
  }

private:
  void clearChunkState() noexcept {
    clearDirectRingSlot();
    releaseLedgerRetention();
    lastClearedBytes_ = 0u;
    if (!ready_) return;
    // Counts and validity frontiers revoke the old values. Every successful
    // producer overwrites the complete published prefix before its count is
    // advanced, while canonical materialization writes all bytes (including
    // alignment gaps). Index entries are revoked by a generation bump; the
    // inactive tables remain untouched and are physically cleared only when
    // the bounded generation domain wraps.
    lastClearedBytes_ = invalidatePinIndexes();
    recordCount_ = 0u;
    semanticBytes_ = 0u;
    emissionHandleCount_ = 0u;
    emissionPayloadBytes_ = 0u;
    rectCount_ = 0u;
    hasPresent_ = false;
    hasReadback_ = false;
    hasQueryIssue_ = false;
    sparseCounts_ = {};
    surfaceCount_ = textureCount_ = bufferCount_ = shaderCount_ = declarationCount_ = queryCount_ =
        0u;
  }

public:
  std::size_t size() const noexcept { return recordCount_; }
  std::size_t retainedCount() const noexcept { return retainer_.size(); }
  // The dependency query is part of the producer projection path.  Keep it
  // qualified by the complete wire identity: object-id-only or pointer-only
  // answers can incorrectly carry a stale generation across a wrapper reuse.
  bool referencesBuffer(const BufferRef& ref) const noexcept {
    if (!ref.valid()) return false;
    std::size_t pin = 0u;
    bool found = false;
    if (!checkedPinHit(storage_->bufferPinIndex, storage_->buffers, bufferCount_, ref.identity,
                       ref.object, found, pin) ||
        !found) {
      return false;
    }
    return true;
  }

  bool referencesQuery(const QueryRef& ref) const noexcept {
    if (!ref.valid()) return false;
    std::size_t pin = 0u;
    bool found = false;
    if (!checkedPinHit(storage_->queryPinIndex, storage_->queries, queryCount_, ref.identity,
                       ref.object, found, pin) ||
        !found) {
      return false;
    }
    return true;
  }

  bool referencesTexture(const TextureRef& ref) const noexcept {
    if (!ref.valid()) return false;
    std::size_t pin = 0u;
    bool found = false;
    if (!checkedPinHit(storage_->texturePinIndex, storage_->textures, textureCount_, ref.identity,
                       ref.object, found, pin) ||
        !found) {
      return false;
    }
    return true;
  }

  bool referencesSurface(const SurfaceRef& ref) const noexcept {
    if (!ref.valid()) return false;
    std::size_t pin = 0u;
    bool found = false;
    if (!checkedPinHit(storage_->surfacePinIndex, storage_->surfaces, surfaceCount_, ref.identity,
                       ref.object, found, pin) ||
        !found) {
      return false;
    }
    return true;
  }

  template <typename Visit>
    requires std::is_nothrow_invocable_r_v<bool, Visit&, const CommittedPendingChunkLease&>
  bool visitCommittedPendingChunkLease(const PeWireObjectRef& expected,
                                       Visit&& visit) const noexcept {
    if (!expected.object || expected.identity.kind > D9C_CHUNK_HANDLE_KIND_QUERY ||
        expected.identity.generation == 0u || expected.identity.objectId == 0u) {
      return false;
    }
    bool committed = false;
    for (std::size_t record = 0u; record < recordCount_; ++record) {
      if (!visitRecordHandles(storage_->records[record],
                              [&](const D9CWireObjectIdentity& identity) noexcept {
                                if (identity.kind == expected.identity.kind &&
                                    identity.generation == expected.identity.generation &&
                                    identity.objectId == expected.identity.objectId) {
                                  committed = true;
                                }
                                return true;
                              })) {
        return false;
      }
    }
    if (!committed) return false;
    const auto match = [&](const auto& pins, std::size_t count) noexcept {
      for (std::size_t i = 0u; i < count; ++i) {
        const auto& pin = pins[i];
        if (!pin.valid() || pin.object != expected.object ||
            !(pin.identity.value.kind == expected.identity.kind &&
              pin.identity.value.generation == expected.identity.generation &&
              pin.identity.value.objectId == expected.identity.objectId)) {
          continue;
        }
        const CommittedPendingChunkLease lease(expected);
        return visit(lease);
      }
      return false;
    };
    switch (expected.identity.kind) {
      case D9C_CHUNK_HANDLE_KIND_SURFACE:
        return match(storage_->surfaces, surfaceCount_);
      case D9C_CHUNK_HANDLE_KIND_TEXTURE:
        return match(storage_->textures, textureCount_);
      case D9C_CHUNK_HANDLE_KIND_BUFFER:
        return match(storage_->buffers, bufferCount_);
      case D9C_CHUNK_HANDLE_KIND_SHADER:
        return match(storage_->shaders, shaderCount_);
      case D9C_CHUNK_HANDLE_KIND_VERTEX_DECL:
        return match(storage_->declarations, declarationCount_);
      case D9C_CHUNK_HANDLE_KIND_QUERY:
        return match(storage_->queries, queryCount_);
      default:
        return false;
    }
  }

  template <typename Visit>
    requires std::is_nothrow_invocable_v<Visit&, const CommittedPendingChunkLease&>
  void visitCommittedPendingChunkLeases(Visit&& visit) const noexcept {
    const auto each = [&](const auto& pins, std::size_t count) noexcept {
      for (std::size_t i = 0u; i < count; ++i) {
        const auto& pin = pins[i];
        if (!pin.valid()) continue;
        bool committed = false;
        for (std::size_t record = 0u; record < recordCount_; ++record) {
          if (!visitRecordHandles(storage_->records[record],
                                  [&](const D9CWireObjectIdentity& identity) noexcept {
                                    if (identity.kind == pin.identity.value.kind &&
                                        identity.generation == pin.identity.value.generation &&
                                        identity.objectId == pin.identity.value.objectId) {
                                      committed = true;
                                    }
                                    return true;
                                  })) {
            return;
          }
        }
        if (!committed) continue;
        visit(CommittedPendingChunkLease(
            PeWireObjectRef{.identity = pin.identity.value, .object = pin.object}));
      }
    };
    each(storage_->surfaces, surfaceCount_);
    each(storage_->textures, textureCount_);
    each(storage_->buffers, bufferCount_);
    each(storage_->shaders, shaderCount_);
    each(storage_->declarations, declarationCount_);
    each(storage_->queries, queryCount_);
  }
  std::size_t semanticBytes() const noexcept { return semanticBytes_; }
  std::size_t clearedBytesLastBoundary() const noexcept { return lastClearedBytes_; }
  std::size_t rectCount() const noexcept { return rectCount_; }
  std::uint64_t settledChunks() const noexcept { return settledChunks_; }
  std::uint64_t nextSourceOrdinal() const noexcept {
    return lastSourceOrdinal_ == std::numeric_limits<std::uint64_t>::max()
               ? 0u
               : lastSourceOrdinal_ + 1u;
  }
  std::uint64_t nextRecordOrdinal() const noexcept {
    return lastRecordOrdinal_ == std::numeric_limits<std::uint64_t>::max()
               ? 0u
               : lastRecordOrdinal_ + 1u;
  }
  bool producerIdentity(D9CCommandChunkProducerIdentity& identity) const noexcept {
    identity = {};
    if (!ready_ || recordCount_ == 0u ||
        settledChunks_ == std::numeric_limits<std::uint64_t>::max()) {
      return false;
    }
    const std::uint64_t first = storage_->records[0].sourceOrdinal;
    const std::uint64_t last = storage_->records[recordCount_ - 1u].sourceOrdinal;
    if (first == 0u || last < first) return false;
    identity = {
        .firstEventOrdinal = settledChunks_ + 1u,
        .lastEventOrdinal = settledChunks_ + 1u,
        .firstSourceOrdinal = first,
        .lastSourceOrdinal = last,
    };
    return true;
  }
  bool emissionMetrics(std::size_t& handles, std::size_t& payload,
                       std::size_t& wire) const noexcept {
    // Admission maintains these frontiers transactionally, so recorder
    // checkpoints and cadence probes are O(1). The full record walk remains
    // reserved for the final immutable emission validation/write.
    if (!ready_ || recordCount_ == 0u ||
        emissionHandleCount_ > std::numeric_limits<std::uint32_t>::max() ||
        emissionPayloadBytes_ > std::numeric_limits<std::uint32_t>::max()) {
      return false;
    }
    const auto layout = planExactCommandChunkLayout(
        static_cast<std::uint32_t>(recordCount_), static_cast<std::uint32_t>(emissionHandleCount_),
        static_cast<std::uint32_t>(emissionPayloadBytes_));
    if (!layout.valid() || layout.totalBytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES) return false;
    handles = emissionHandleCount_;
    payload = emissionPayloadBytes_;
    wire = layout.totalBytes;
    return true;
  }

  // Recorder checkpoints and cadence probes only need the maintained logical
  // frontiers.  Keep exact wire planning in emissionMetrics() as the checked
  // cold reference and in the final emitter, where wire bytes are consumed.
  // Private admission proves the exact layout before publishing these counts;
  // rollback/reset/settle restore or clear that already-proved frontier.
  PeSemanticEmissionFrontier fastFrontier() const noexcept {
    return {.recordCount = recordCount_,
            .handleCount = emissionHandleCount_,
            .payloadBytes = emissionPayloadBytes_};
  }

  bool emissionFrontier(PeSemanticEmissionFrontier& out) const noexcept {
    out = {};
    if (!ready_ || recordCount_ == 0u || recordCount_ > std::numeric_limits<std::uint32_t>::max() ||
        emissionHandleCount_ > std::numeric_limits<std::uint32_t>::max() ||
        emissionPayloadBytes_ > std::numeric_limits<std::uint32_t>::max() ||
        !fitsStagedWire(emissionHandleCount_, emissionPayloadBytes_)) {
      return false;
    }
    out = {.recordCount = recordCount_,
           .handleCount = emissionHandleCount_,
           .payloadBytes = emissionPayloadBytes_};
    return true;
  }

#include "d3d9_pe_semantic_emit.inc.hpp"

  template <typename Admit>
    requires std::is_nothrow_invocable_r_v<bool, Admit&>
  bool recordAdmission(Admit&& admit) noexcept {
    auto&& operation = admit;
    auto* ledger = LedgerAccess::resolve(dxmt9::core::CopyMaterializationOwner::Pe);
    if (!ledger) return operation();

    const auto before = ownedMaterializedBytes();
    dxmt9::core::CopyMaterializationEvent event(
        ledger, dxmt9::core::CopyMaterializationClass::PeSemanticOwnerAdmission, 0u);
    if (!operation()) {
      event.cancel();
      return false;
    }
    const auto after = ownedMaterializedBytes();
    const auto admittedBytes = after >= before ? after - before : 0u;
    event.setBytes(admittedBytes);
    event.commit();
    ledger->retain(dxmt9::core::CopyMaterializationClass::PeSemanticOwnerAdmission, admittedBytes);
    admissionLedger_ = ledger;
    return true;
  }

  void releaseLedgerRetention() noexcept {
    const auto admissionBytes = ownedMaterializedBytes();
    if (admissionLedger_ && admissionBytes != 0u) {
      admissionLedger_->release(dxmt9::core::CopyMaterializationClass::PeSemanticOwnerAdmission,
                                admissionBytes);
    }
    admissionLedger_ = nullptr;
    if (exactWireLedger_ && exactWireRetainedBytes_ != 0u) {
      exactWireLedger_->release(dxmt9::core::CopyMaterializationClass::PeWireFinal,
                                exactWireRetainedBytes_);
    }
    exactWireLedger_ = nullptr;
    exactWireRetainedBytes_ = 0u;
  }

  StateCheckpoint checkpointState() const noexcept {
    return {.records = recordCount_,
            .semanticBytes = semanticBytes_,
            .emissionHandles = emissionHandleCount_,
            .emissionPayloadBytes = emissionPayloadBytes_,
            .rects = rectCount_,
            .sparse = sparseCounts_.values,
            .pins = {surfaceCount_, textureCount_, bufferCount_, shaderCount_, declarationCount_,
                     queryCount_},
            .retained = retainer_.beginAcquire()};
  }

  ConstantStateCheckpoint checkpointConstantState() const noexcept {
    return {.records = recordCount_,
            .semanticBytes = semanticBytes_,
            .emissionHandles = emissionHandleCount_,
            .emissionPayloadBytes = emissionPayloadBytes_};
  }

  void rollback(const ConstantStateCheckpoint& checkpoint) noexcept {
    const auto recordsBeforeRollback = recordCount_;
    const auto handlesBeforeRollback = emissionHandleCount_;
    const auto payloadBeforeRollback = emissionPayloadBytes_;
    recordCount_ = checkpoint.records;
    semanticBytes_ = checkpoint.semanticBytes;
    emissionHandleCount_ = checkpoint.emissionHandles;
    emissionPayloadBytes_ = checkpoint.emissionPayloadBytes;
    if (recordCount_ < MaxRecords) storage_->records[recordCount_] = {};
    for (std::size_t i = checkpoint.records;
         i < std::min(recordsBeforeRollback, Storage::maxWireRecords); ++i) {
      storage_->wireRecords[i] = {};
    }
    for (std::size_t i = checkpoint.emissionHandles;
         i < std::min(handlesBeforeRollback, Storage::maxWireHandles); ++i) {
      storage_->wireHandles[i] = {};
    }
    if (checkpoint.emissionPayloadBytes < payloadBeforeRollback &&
        checkpoint.emissionPayloadBytes < Storage::maxWirePayloadBytes) {
      const auto count = std::min(payloadBeforeRollback - checkpoint.emissionPayloadBytes,
                                  Storage::maxWirePayloadBytes - checkpoint.emissionPayloadBytes);
      std::fill_n(payloadArenaPtr() + checkpoint.emissionPayloadBytes, count, std::byte{0});
    }
  }

  void rollback(const StateCheckpoint& checkpoint) noexcept {
    const auto recordsBeforeRollback = recordCount_;
    const auto handlesBeforeRollback = emissionHandleCount_;
    const auto payloadBeforeRollback = emissionPayloadBytes_;
    retainer_.rollback(checkpoint.retained);
    recordCount_ = checkpoint.records;
    semanticBytes_ = checkpoint.semanticBytes;
    emissionHandleCount_ = checkpoint.emissionHandles;
    emissionPayloadBytes_ = checkpoint.emissionPayloadBytes;
    rectCount_ = checkpoint.rects;
    sparseCounts_.values = checkpoint.sparse;
    clearPins(storage_->surfaces, checkpoint.pins[0], surfaceCount_);
    clearPins(storage_->textures, checkpoint.pins[1], textureCount_);
    clearPins(storage_->buffers, checkpoint.pins[2], bufferCount_);
    clearPins(storage_->shaders, checkpoint.pins[3], shaderCount_);
    clearPins(storage_->declarations, checkpoint.pins[4], declarationCount_);
    clearPins(storage_->queries, checkpoint.pins[5], queryCount_);
    // A failed admission after the owner is already full has no speculative
    // record slot to clear; indexing records[MaxRecords] would be OOB.
    if (recordCount_ < MaxRecords) {
      storage_->records[recordCount_] = {};
    }
    for (std::size_t i = checkpoint.records;
         i < std::min(recordsBeforeRollback, Storage::maxWireRecords); ++i) {
      storage_->wireRecords[i] = {};
    }
    for (std::size_t i = checkpoint.emissionHandles;
         i < std::min(handlesBeforeRollback, Storage::maxWireHandles); ++i) {
      storage_->wireHandles[i] = {};
    }
    if (checkpoint.emissionPayloadBytes < payloadBeforeRollback &&
        checkpoint.emissionPayloadBytes < Storage::maxWirePayloadBytes) {
      const auto count = std::min(payloadBeforeRollback - checkpoint.emissionPayloadBytes,
                                  Storage::maxWirePayloadBytes - checkpoint.emissionPayloadBytes);
      std::fill_n(payloadArenaPtr() + checkpoint.emissionPayloadBytes, count, std::byte{0});
    }
    bool anyPresent = false;
    bool anyReadback = false;
    bool anyQueryIssue = false;
    for (std::size_t k = 0u; k < recordCount_; ++k) {
      const auto t = storage_->wireRecords[k].type;
      if (t == D9C_COMMAND_RECORD_PRESENT) {
        anyPresent = true;
      } else if (t == D9C_COMMAND_RECORD_READBACK) {
        anyReadback = true;
      } else if (t == D9C_COMMAND_RECORD_QUERY_ISSUE) {
        anyQueryIssue = true;
      }
    }
    hasPresent_ = anyPresent;
    hasReadback_ = anyReadback;
    hasQueryIssue_ = anyQueryIssue;
    rebuildPinIndexes();
  }

  // Settlement of the prepared witness. The capacity proof already aligned and
  // bounded this record's frontier, so publication is an assignment guarded by
  // the same destination-identity check the append entry made.
  bool cacheEmissionMetrics(const auto& prepared,
                            const PreparedAppendAuthority& authority) noexcept {
    // Resource acquisition inside the serializer can invoke callbacks. Keep
    // the original post-source validity/frontier requalification; the removed
    // quota recheck was in compact copySparsePlan, not in admissibleAt.
    if (!authority.binds(prepared, *this)) return false;
    emissionPayloadBytes_ = prepared.nextEmissionPayloadBytes;
    emissionHandleCount_ = prepared.nextEmissionHandleCount;
    return true;
  }

  bool cacheEmissionMetrics(const PeSemanticPreparedConstantRecord& prepared,
                            const PreparedAppendAuthority& authority) noexcept {
    if (!authority.binds(prepared, *this)) return false;
    emissionPayloadBytes_ = prepared.nextEmissionPayloadBytes;
    emissionHandleCount_ = prepared.nextEmissionHandleCount;
    return true;
  }

  template <typename PinArray>
  bool checkedPinHit(const PinIndex<kPinIndexCapacity>& index, const PinArray& pins,
                     std::size_t count, const D9CWireObjectIdentity& identity, const void* object,
                     bool& found, std::size_t& outPin) const noexcept {
    const PeSemanticPinIndexEntry* hit = nullptr;
    if (!findPinIndex(index, identity, pinIndexGeneration_, outPin, hit)) {
      found = false;
      return true;
    }
    // The table is only a locator.  The typed prefix is authoritative for
    // every field, including the physical pointer, and malformed hits fail
    // closed instead of becoming a new acquisition.
    if (hit == nullptr || hit->identity.kind != identity.kind ||
        hit->identity.generation != identity.generation ||
        hit->identity.objectId != identity.objectId || outPin >= count || !pins[outPin].valid() ||
        pins[outPin].object != object || pins[outPin].identity.value.kind != identity.kind ||
        pins[outPin].identity.value.generation != identity.generation ||
        pins[outPin].identity.value.objectId != identity.objectId) {
      return false;
    }
    found = true;
    return true;
  }

  template <typename PinArray>
  bool findOrValidateExistingPin(const PinIndex<kPinIndexCapacity>& index, const PinArray& pins,
                                 std::size_t count, const D9CWireObjectIdentity& identity,
                                 const void* object, bool& existing,
                                 std::size_t& existingPin) const noexcept {
    return checkedPinHit(index, pins, count, identity, object, existing, existingPin);
  }

  template <typename PinArray>
  static void clearPins(PinArray& pins, std::size_t from, std::size_t& count) noexcept {
    for (std::size_t i = from; i < count; ++i)
      pins[i] = {};
    count = from;
  }

  // Owner-state-dependent header validation. The role/rule facts are resolved
  // once by the prepared witness; only the destination-relative checks below
  // depend on the owner, so a prepared append never re-reads the static tables.
  bool validAdmissionEnvelope(PeSemanticProducerKind producer, std::uint32_t recordType,
                              std::uint32_t recordFlags, std::uint64_t sourceOrdinal,
                              std::uint64_t recordOrdinal, const RecordRule* rule,
                              bool producerMatches) const noexcept {
    if (recordCount_ >= MaxRecords || sourceOrdinal == 0u || recordOrdinal == 0u ||
        !producerMatches)
      return false;
    if (recordCount_ != 0u &&
        (recordOrdinal <= storage_->records[recordCount_ - 1u].recordOrdinal ||
         sourceOrdinal <= storage_->records[recordCount_ - 1u].sourceOrdinal)) {
      return false;
    }
    return rule != nullptr && recordType == rule->type &&
           (recordFlags & ~rule->allowedRecordFlags) == 0u &&
           producer != PeSemanticProducerKind::Count;
  }

  template <PeSemanticRecordInputLike Input>
  bool validAdmissionHeader(const Input& input, const RecordRule* rule, bool producerMatches,
                            bool constantProducer, bool upProducer) const noexcept {
    if (!validPeSemanticInput(input)) return false;
    const auto& staged = stagedPeSemanticInput(input);
    const auto& sparse = peSemanticSparse(input);
    const auto sourceOrdinal = peSemanticSourceOrdinal(input);
    const auto recordOrdinal = peSemanticRecordOrdinal(input);
    if (!validAdmissionEnvelope(staged.producer, peSemanticRecordType(input), staged.recordFlags,
                                sourceOrdinal, recordOrdinal, rule, producerMatches)) {
      return false;
    }
    if ((!constantProducer && !staged.constantBytes.empty()) ||
        (!upProducer && (!sparse.upIndexData.empty() || !sparse.upVertexData.empty())) ||
        (staged.producer != PeSemanticProducerKind::Clear && !staged.clearRects.empty())) {
      return false;
    }
    switch (staged.producer) {
      case PeSemanticProducerKind::Present:
        return staged.surface0.valid();
      case PeSemanticProducerKind::StretchRect:
      case PeSemanticProducerKind::UpdateSurface:
      case PeSemanticProducerKind::Readback:
        return staged.surface0.valid() && staged.surface1.valid();
      case PeSemanticProducerKind::ColorFill:
        return staged.surface0.valid();
      case PeSemanticProducerKind::UpdateTexture:
        return staged.texture0.valid() && staged.texture1.valid();
      case PeSemanticProducerKind::QueryIssue:
        return staged.query.valid();
      case PeSemanticProducerKind::ReszDepthResolve:
        return staged.surface0.valid() && staged.texture0.valid();
      case PeSemanticProducerKind::GenerateMipmaps:
        return staged.texture0.valid();
      case PeSemanticProducerKind::DrawPrimitive:
      case PeSemanticProducerKind::DrawIndexedPrimitive:
      case PeSemanticProducerKind::DrawPrimitiveUp:
      case PeSemanticProducerKind::DrawIndexedPrimitiveUp:
      case PeSemanticProducerKind::ApplyState:
        return true;
      case PeSemanticProducerKind::VsFloatConstant:
      case PeSemanticProducerKind::VsIntConstant:
      case PeSemanticProducerKind::VsBoolConstant:
      case PeSemanticProducerKind::PsFloatConstant:
      case PeSemanticProducerKind::PsIntConstant:
      case PeSemanticProducerKind::PsBoolConstant:
        return validConstantInput(input);
      case PeSemanticProducerKind::Clear:
        return staged.clear.rectCount == staged.clearRects.size();
      case PeSemanticProducerKind::CommitSharedUploadRanges:
      case PeSemanticProducerKind::UploadTextureSubresource:
      case PeSemanticProducerKind::Count:
        return false;
    }
    return false;
  }

  template <PeSemanticRecordInputLike Input>
  bool validAdmissionHeader(const Input& input) const noexcept {
    const auto& staged = stagedPeSemanticInput(input);
    const auto* policy = peSemanticProducerPolicy(peSemanticRecordType(input));
    return validAdmissionHeader(input, recordRule(peSemanticRecordType(input)),
                                policy != nullptr && policy->kind == staged.producer,
                                isPeSemanticConstantProducer(staged.producer),
                                isPeSemanticUpProducer(staged.producer));
  }

  template <PeSemanticRecordInputLike Input, std::size_t IdentityCapacity, typename AdmissionPlanT>
  bool validAdmissionHeader(
      const Input& input,
      const PeSemanticPreparedRecordT<IdentityCapacity, AdmissionPlanT>& prepared) const noexcept {
    return validAdmissionHeader(input, prepared.rule, prepared.producerMatchesRecordType,
                                prepared.constantProducer, prepared.upProducer);
  }

  bool validAdmissionHeader(const PeSemanticConstantRecordInput& input,
                            const PeSemanticPreparedConstantRecord& prepared) const noexcept {
    return validPeSemanticInput(input) && isPeSemanticConstantProducer(input.producer) &&
           validAdmissionEnvelope(input.producer, input.recordType, input.recordFlags,
                                  input.sourceOrdinal, input.recordOrdinal, prepared.rule,
                                  prepared.producerMatchesRecordType) &&
           validConstantInput(input.producer, input.setConst, input.constantBytes);
  }

  bool validAdmissionHeader(const PeSemanticSparsePlanRecordInput& input,
                            const auto& prepared) const noexcept {
    return isPeSemanticSparseProducer(input.producer) &&
           validAdmissionEnvelope(input.producer, input.recordType, input.recordFlags,
                                  input.sourceOrdinal, input.recordOrdinal, prepared.rule,
                                  prepared.producerMatchesRecordType);
  }

  template <PeSemanticRecordInputLike Input>
  bool copyFixedValues(const Input& input, PeSemanticRecordSlot& slot) noexcept {
    const auto& staged = stagedPeSemanticInput(input);
    slot.producer = staged.producer;
    slot.recordType = peSemanticRecordType(input);
    slot.recordFlags = staged.recordFlags;
    slot.sourceOrdinal = peSemanticSourceOrdinal(input);
    slot.recordOrdinal = peSemanticRecordOrdinal(input);
    // Generic call-local staging selects only this producer's fixed family;
    // compact and constant inputs use their smaller staging types instead.
    switch (staged.producer) {
      case PeSemanticProducerKind::DrawPrimitive:
      case PeSemanticProducerKind::DrawIndexedPrimitive:
      case PeSemanticProducerKind::DrawPrimitiveUp:
      case PeSemanticProducerKind::DrawIndexedPrimitiveUp:
      case PeSemanticProducerKind::ApplyState:
        slot.draw = staged.draw;
        break;
      case PeSemanticProducerKind::VsFloatConstant:
      case PeSemanticProducerKind::VsIntConstant:
      case PeSemanticProducerKind::VsBoolConstant:
      case PeSemanticProducerKind::PsFloatConstant:
      case PeSemanticProducerKind::PsBoolConstant:
      case PeSemanticProducerKind::PsIntConstant:
        slot.setConst = staged.setConst;
        break;
      case PeSemanticProducerKind::Clear:
        slot.clear = staged.clear;
        break;
      case PeSemanticProducerKind::Present:
        slot.present = staged.present;
        break;
      case PeSemanticProducerKind::StretchRect:
        slot.stretchRect = staged.stretchRect;
        break;
      case PeSemanticProducerKind::ColorFill:
        slot.colorFill = staged.colorFill;
        break;
      case PeSemanticProducerKind::UpdateSurface:
        slot.updateSurface = staged.updateSurface;
        break;
      case PeSemanticProducerKind::QueryIssue:
        slot.queryIssue = staged.queryIssue;
        break;
      case PeSemanticProducerKind::UpdateTexture:
      case PeSemanticProducerKind::Readback:
      case PeSemanticProducerKind::ReszDepthResolve:
      case PeSemanticProducerKind::GenerateMipmaps:
      case PeSemanticProducerKind::CommitSharedUploadRanges:
      case PeSemanticProducerKind::UploadTextureSubresource:
      case PeSemanticProducerKind::Count:
        break;
    }
    return true;
  }

  bool copyFixedValues(const PeSemanticConstantRecordInput& input,
                       PeSemanticConstantRecordStaging& slot) noexcept {
    slot.setConst = input.setConst;
    return true;
  }

  bool copyFixedValues(const PeSemanticSparsePlanRecordInput& input,
                       PeSemanticSparsePlanRecordStaging& slot) noexcept {
    (void)input;
    (void)slot;
    // The draw header is derived by writeSparsePlanPayloadQualified(), where
    // the writer already owns the fresh qualified source callback.
    return true;
  }

  template <PeSemanticRecordInputLike Input>
  static bool validConstantInput(const Input& input) noexcept {
    const auto& staged = stagedPeSemanticInput(input);
    return validConstantInput(staged.producer, staged.setConst, staged.constantBytes);
  }

  static bool validConstantInput(PeSemanticProducerKind producer,
                                 const D9CCommandChunkWireSetConst& setConst,
                                 std::span<const std::byte> constantBytes) noexcept {
    const bool boolean = producer == PeSemanticProducerKind::VsBoolConstant ||
                         producer == PeSemanticProducerKind::PsBoolConstant;
    const auto elementBytes = boolean ? 4u : 16u;
    const auto expected = static_cast<std::uint64_t>(setConst.registerCount) * elementBytes;
    const auto limit = boolean ? 16u : 256u;
    return setConst.registerCount <= limit && expected == constantBytes.size();
  }

  template <typename Object, typename Identity>
  PinIndex<kPinIndexCapacity>& pinIndex() noexcept {
    if constexpr (std::is_same_v<Object, D9CSurface>) return storage_->surfacePinIndex;
    if constexpr (std::is_same_v<Object, D9CTexture>) return storage_->texturePinIndex;
    if constexpr (std::is_same_v<Object, D9CBuffer>) return storage_->bufferPinIndex;
    if constexpr (std::is_same_v<Object, D9CShader>) return storage_->shaderPinIndex;
    if constexpr (std::is_same_v<Object, D9CVertexDecl>) return storage_->declarationPinIndex;
    return storage_->queryPinIndex;
  }

  template <typename Object, typename Identity, typename Ref, typename PinArray, typename Retain,
            typename Prepared, typename MappingEntry = typename Prepared::IdentityEntry>
  bool pinPrepared(Ref ref, PinArray& pins, std::size_t& count, std::uint32_t& out,
                   const Prepared& prepared, Retain retain, std::uint32_t* wireIndex = nullptr,
                   const MappingEntry* qualifiedMapping = nullptr) noexcept {
    if (wireIndex) *wireIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
    if (!ref.object) {
      if (ref.identity.kind != 0u || ref.identity.generation != 0u || ref.identity.objectId != 0u) {
        return false;
      }
      out = kPeSemanticNoSlot;
      return true;
    }
    if (!ref.valid()) return false;
    const Identity identity{.value = ref.identity};
    if (!identity.valid()) return false;
    const auto* mapping = qualifiedMapping;
    if (mapping != nullptr) {
      if (!std::remove_cvref_t<decltype(prepared.identityWitness)>::sameIdentity(mapping->identity,
                                                                                 ref.identity) ||
          mapping->object != ref.object)
        return false;
    } else {
      mapping = prepared.identityWitness.findPin(ref);
    }
    if (!mapping) return false;
    const auto preparedPin = mapping->pin;
    if (wireIndex) {
      if (mapping->wireIndex >= prepared.identityWitness.wireCount) return false;
      *wireIndex = mapping->wireIndex;
    }
    const std::size_t index = preparedPin;
    if (index < count) {
      if (!pins[index].valid() || pins[index].object != ref.object ||
          pins[index].identity.value.kind != identity.value.kind ||
          pins[index].identity.value.generation != identity.value.generation ||
          pins[index].identity.value.objectId != identity.value.objectId) {
        return false;
      }
      out = preparedPin;
      return true;
    }
    if (index != count) return false;
    if (index == MaxPins || !retain(static_cast<Object*>(ref.object), retainedCheckpoint_))
      return false;
    pins[index] = {.object = static_cast<Object*>(ref.object), .identity = identity};
    auto& indexTable = pinIndex<Object, Identity>();
    if (!insertPinIndex(indexTable, identity.value, static_cast<std::uint32_t>(index),
                        pinIndexGeneration_)) {
      return false;
    }
    ++count;
    out = static_cast<std::uint32_t>(index);
    return true;
  }

  // identityWitness.add() at compact admission proved the expected kind and
  // nonzero generation/objectId; the mapping and fresh full source
  // identity/pointer equality below are the typed validity proof here.
  template <typename Object, typename Identity, typename Prepared>
  bool makeQualifiedBinding(const PeWireObjectRef& ref, const PeSemanticBindingLocator& locator,
                            const Prepared& prepared, std::size_t globalFirst,
                            QualifiedBinding<Object, Identity>& out) const noexcept {
    if (locator.mappingOrdinal >= prepared.identityWitness.count) return false;
    const auto& mapping = prepared.identityWitness.entries[locator.mappingOrdinal];
    if (!std::remove_cvref_t<decltype(prepared.identityWitness)>::sameIdentity(mapping.identity,
                                                                               ref.identity) ||
        mapping.object != ref.object || mapping.wireIndex >= prepared.identityWitness.wireCount ||
        globalFirst > std::numeric_limits<std::uint32_t>::max() - mapping.wireIndex) {
      return false;
    }
    out = QualifiedBinding<Object, Identity>(static_cast<Object*>(ref.object), ref.identity,
                                             mapping.pin, mapping.wireIndex);
    return true;
  }

  template <typename Object, typename Identity, typename PinArray, typename Retain>
  bool pinPreparedQualifiedBinding(PinArray& pins, std::size_t& count, std::uint32_t& wireIndex,
                                   const QualifiedBinding<Object, Identity>& binding,
                                   Retain retain) noexcept {
    wireIndex = binding.wire_;
    const std::size_t index = binding.pin_;
    if (index < count) {
      if (!pins[index].valid() || pins[index].object != binding.object_ ||
          pins[index].identity.value.kind != binding.identity_.kind ||
          pins[index].identity.value.generation != binding.identity_.generation ||
          pins[index].identity.value.objectId != binding.identity_.objectId) {
        return false;
      }
      return true;
    }
    // Warm hits only need the wire identity fields above. Materialize the
    // typed identity after that branch, preserving the pre-retain snapshot
    // needed for a new physical pin without copying it on every hit.
    const Identity identity{.value = binding.identity_};
    if (index != count || index == MaxPins || !retain(binding.object_, retainedCheckpoint_)) {
      return false;
    }
    pins[index] = {.object = binding.object_, .identity = identity};
    auto& indexTable = pinIndex<Object, Identity>();
    if (!insertPinIndex(indexTable, identity.value, static_cast<std::uint32_t>(index),
                        pinIndexGeneration_)) {
      return false;
    }
    ++count;
    return true;
  }

  template <typename Ref>
  static bool typedOptionalRef(const PeWireObjectRef& source, Ref& out) noexcept {
    out = qualifyLocalRef<Ref>(source);
    const bool hasObject = source.object != nullptr;
    const bool hasIdentity = source.identity.kind != 0u || source.identity.generation != 0u ||
                             source.identity.objectId != 0u;
    return hasObject ? out.valid() : !hasIdentity;
  }

  template <PeSemanticRecordInputLike Input>
  bool copyDirectPins(const Input& input, PeSemanticRecordSlot& slot,
                      const auto& prepared) noexcept {
    const auto& staged = stagedPeSemanticInput(input);
    const auto retainSurface = [this](D9CSurface* p,
                                      D3D9PePendingCommandRetainer::Acquired& acquired) {
      return retainer_.retainSurface(p, acquired, warmRetainerCapacity);
    };
    const auto retainTexture = [this](D9CTexture* p,
                                      D3D9PePendingCommandRetainer::Acquired& acquired) {
      return retainer_.retainTexture(p, acquired, warmRetainerCapacity);
    };
    const auto retainBuffer = [this](D9CBuffer* p,
                                     D3D9PePendingCommandRetainer::Acquired& acquired) {
      return retainer_.retainBuffer(p, acquired, warmRetainerCapacity);
    };
    const auto retainShader = [this](D9CShader* p,
                                     D3D9PePendingCommandRetainer::Acquired& acquired) {
      return retainer_.retainShader(p, acquired, warmRetainerCapacity);
    };
    const auto retainDeclaration = [this](D9CVertexDecl* p,
                                          D3D9PePendingCommandRetainer::Acquired& acquired) {
      return retainer_.retainVdecl(p, acquired, warmRetainerCapacity);
    };
    const auto retainQuery = [this](D9CQuery* p, D3D9PePendingCommandRetainer::Acquired& acquired) {
      return retainer_.retainQuery(p, acquired, warmRetainerCapacity);
    };
    return pinPrepared<D9CSurface, PeSemanticSurfaceIdentity>(staged.surface0, storage_->surfaces,
                                                              surfaceCount_, slot.surface0,
                                                              prepared, retainSurface) &&
           pinPrepared<D9CSurface, PeSemanticSurfaceIdentity>(staged.surface1, storage_->surfaces,
                                                              surfaceCount_, slot.surface1,
                                                              prepared, retainSurface) &&
           pinPrepared<D9CTexture, PeSemanticTextureIdentity>(staged.texture0, storage_->textures,
                                                              textureCount_, slot.texture0,
                                                              prepared, retainTexture) &&
           pinPrepared<D9CTexture, PeSemanticTextureIdentity>(staged.texture1, storage_->textures,
                                                              textureCount_, slot.texture1,
                                                              prepared, retainTexture) &&
           pinPrepared<D9CBuffer, PeSemanticBufferIdentity>(staged.buffer0, storage_->buffers,
                                                            bufferCount_, slot.buffer0, prepared,
                                                            retainBuffer) &&
           pinPrepared<D9CBuffer, PeSemanticBufferIdentity>(staged.buffer1, storage_->buffers,
                                                            bufferCount_, slot.buffer1, prepared,
                                                            retainBuffer) &&
           pinPrepared<D9CShader, PeSemanticShaderIdentity>(staged.shader0, storage_->shaders,
                                                            shaderCount_, slot.shader0, prepared,
                                                            retainShader) &&
           pinPrepared<D9CShader, PeSemanticShaderIdentity>(staged.shader1, storage_->shaders,
                                                            shaderCount_, slot.shader1, prepared,
                                                            retainShader) &&
           pinPrepared<D9CVertexDecl, PeSemanticDeclarationIdentity>(
               staged.declaration, storage_->declarations, declarationCount_, slot.declaration,
               prepared, retainDeclaration) &&
           pinPrepared<D9CQuery, PeSemanticQueryIdentity>(
               staged.query, storage_->queries, queryCount_, slot.query, prepared, retainQuery);
  }

  template <PeSemanticRecordInputLike Input>
  bool copyPreparedFixedAndDirect(const Input& input, PeSemanticRecordSlot& slot,
                                  const auto& prepared, const PreparedAppendAuthority&) noexcept {
    if (!copyFixedValues(input, slot)) {
      lastAdmissionFailure_ = AdmissionFailure::Fixed;
      return false;
    }
    if (!copyDirectPins(input, slot, prepared)) {
      lastAdmissionFailure_ = AdmissionFailure::DirectPins;
      return false;
    }
    return true;
  }

  bool copyPreparedFixedAndDirect(const PeSemanticConstantRecordInput& input,
                                  PeSemanticConstantRecordStaging& slot,
                                  const PeSemanticPreparedConstantRecord&,
                                  const PreparedAppendAuthority&) noexcept {
    if (copyFixedValues(input, slot)) return true;
    lastAdmissionFailure_ = AdmissionFailure::Fixed;
    return false;
  }

  bool copyPreparedFixedAndDirect(const PeSemanticSparsePlanRecordInput& input,
                                  PeSemanticSparsePlanRecordStaging& slot, const auto&,
                                  const PreparedAppendAuthority&) noexcept {
    if (copyFixedValues(input, slot)) return true;
    lastAdmissionFailure_ = AdmissionFailure::Fixed;
    return false;
  }

  bool appendLogicalBytes(std::span<const std::byte> source, PeSemanticArenaRange& range) noexcept {
    if (source.empty()) {
      range = {};
      return true;
    }
    if (semanticBytes_ > MaxSemanticBytes || source.size() > MaxSemanticBytes - semanticBytes_ ||
        source.size() > std::numeric_limits<std::uint32_t>::max())
      return false;
    // semanticBytes_ remains the logical quota frontier, not a byte arena.
    range = {.offset = 0u, .count = static_cast<std::uint32_t>(source.size())};
    semanticBytes_ += source.size();
    return true;
  }

  bool appendLogicalBytes(std::span<const std::byte> source) noexcept {
    PeSemanticArenaRange ignored;
    return appendLogicalBytes(source, ignored);
  }

  template <PeSemanticRecordInputLike Input>
  bool copySparse(const Input& input, PeSemanticRecordSlot& slot, const auto& prepared) noexcept {
    const auto& s = peSemanticSparse(input);
    const auto& layout = prepared.sparseLayout;
    const bool sparseProducer = isPeSemanticSparseProducer(stagedPeSemanticInput(input).producer);
    if (!layout.valid || layout.sectionCount > D9C_COMMAND_CHUNK_SECTION_COUNT) {
      lastAdmissionFailure_ = AdmissionFailure::SparseSchema;
      return false;
    }
    // Generic inputs retain the old oracle envelope even when their producer
    // does not publish a sparse payload. Their foreign sparse fields still
    // consume logical quotas and still go through the occurrence-qualified
    // pin path; only the closed typed producer adapters may prove absence.
    const auto withinSchema = [](std::uint16_t kind, std::size_t count) noexcept {
      const auto* rule = sectionRule(kind);
      return rule != nullptr && count <= rule->maxCount;
    };
    if (!withinSchema(D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, s.renderStates.size()) ||
        !withinSchema(D9C_COMMAND_CHUNK_SECTION_TEXTURE, s.textures.size()) ||
        !withinSchema(D9C_COMMAND_CHUNK_SECTION_STREAM, s.streams.size()) ||
        !withinSchema(D9C_COMMAND_CHUNK_SECTION_SHADER, s.shaders.size()) ||
        !withinSchema(D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT, s.vertexInputs.size()) ||
        !withinSchema(D9C_COMMAND_CHUNK_SECTION_INDEX_BUFFER, s.indexBuffers.size()) ||
        !withinSchema(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET, s.renderTargets.size()) ||
        !withinSchema(D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL, s.depthStencils.size()) ||
        !withinSchema(D9C_COMMAND_CHUNK_SECTION_VIEWPORT, s.viewports.size()) ||
        !withinSchema(D9C_COMMAND_CHUNK_SECTION_SCISSOR, s.scissors.size()) ||
        !withinSchema(D9C_COMMAND_CHUNK_SECTION_MATERIAL, s.materials.size()) ||
        !withinSchema(D9C_COMMAND_CHUNK_SECTION_CLIP_PLANE, s.clipPlanes.size()) ||
        !withinSchema(D9C_COMMAND_CHUNK_SECTION_TEXTURE_STAGE_STATE, s.textureStageStates.size()) ||
        !withinSchema(D9C_COMMAND_CHUNK_SECTION_SAMPLER_STATE, s.samplerStates.size()) ||
        !withinSchema(D9C_COMMAND_CHUNK_SECTION_TRANSFORM, s.transforms.size()) ||
        !withinSchema(D9C_COMMAND_CHUNK_SECTION_LIGHT, s.lights.size()) ||
        !withinSchema(D9C_COMMAND_CHUNK_SECTION_LIGHT_ENABLE, s.lightEnables.size())) {
      lastAdmissionFailure_ = AdmissionFailure::SparseSchema;
      return false;
    }
    const auto& quota = sparseProducer ? layout.quotaDeltas : prepared.plan.sparseCounts;
    const auto consume = [&](std::size_t kind, std::size_t sourceCount,
                             PeSemanticArenaRange& range) noexcept {
      if (kind >= quota.size() || sourceCount != quota[kind]) return false;
      const auto count = quota[kind];
      if (count == 0u) {
        range = {};
        return true;
      }
      if (sparseCounts_.values[kind] > MaxSparseValues ||
          count > MaxSparseValues - sparseCounts_.values[kind])
        return false;
      range = {.offset = 0u, .count = static_cast<std::uint32_t>(count)};
      sparseCounts_.values[kind] += count;
      return true;
    };
    if (!consume(kRenderStates, s.renderStates.size(), slot.renderStates) ||
        !consume(kViewports, s.viewports.size(), slot.viewports) ||
        !consume(kScissors, s.scissors.size(), slot.scissors) ||
        !consume(kMaterials, s.materials.size(), slot.materials) ||
        !consume(kClipPlanes, s.clipPlanes.size(), slot.clipPlanes) ||
        !consume(kTextureStageStates, s.textureStageStates.size(), slot.textureStageStates) ||
        !consume(kSamplerStates, s.samplerStates.size(), slot.samplerStates) ||
        !consume(kTransforms, s.transforms.size(), slot.transforms) ||
        !consume(kLights, s.lights.size(), slot.lights) ||
        !consume(kLightEnables, s.lightEnables.size(), slot.lightEnables)) {
      lastAdmissionFailure_ = AdmissionFailure::SparseArena;
      return false;
    }
    return copyBindingSparse(s, slot, prepared);
  }

  template <PeSemanticRecordInputLike Input>
  bool copyVariablePayloads(const Input& input, PeSemanticRecordSlot& slot) noexcept {
    const auto& staged = stagedPeSemanticInput(input);
    const auto& sparse = peSemanticSparse(input);
    slot.vsFloatConstant = {.startRegister = sparse.vsFloatConstants.startRegister,
                            .registerCount = sparse.vsFloatConstants.registerCount};
    slot.vsIntConstant = {.startRegister = sparse.vsIntConstants.startRegister,
                          .registerCount = sparse.vsIntConstants.registerCount};
    slot.vsBoolConstant = {.startRegister = sparse.vsBoolConstants.startRegister,
                           .registerCount = sparse.vsBoolConstants.registerCount};
    slot.psFloatConstant = {.startRegister = sparse.psFloatConstants.startRegister,
                            .registerCount = sparse.psFloatConstants.registerCount};
    slot.psIntConstant = {.startRegister = sparse.psIntConstants.startRegister,
                          .registerCount = sparse.psIntConstants.registerCount};
    slot.psBoolConstant = {.startRegister = sparse.psBoolConstants.startRegister,
                           .registerCount = sparse.psBoolConstants.registerCount};
    if (!appendLogicalBytes(staged.constantBytes, slot.constantBytes) ||
        !appendLogicalBytes(sparse.vsFloatConstants.registerBytes, slot.vsFloatConstants) ||
        !appendLogicalBytes(sparse.vsIntConstants.registerBytes, slot.vsIntConstants) ||
        !appendLogicalBytes(sparse.vsBoolConstants.registerBytes, slot.vsBoolConstants) ||
        !appendLogicalBytes(sparse.psFloatConstants.registerBytes, slot.psFloatConstants) ||
        !appendLogicalBytes(sparse.psIntConstants.registerBytes, slot.psIntConstants) ||
        !appendLogicalBytes(sparse.psBoolConstants.registerBytes, slot.psBoolConstants) ||
        !appendLogicalBytes(sparse.upIndexData, slot.upIndexBytes) ||
        !appendLogicalBytes(sparse.upVertexData, slot.upVertexBytes))
      return false;
    slot.clearRects = {};
    if (!staged.clearRects.empty()) {
      if (rectCount_ > MaxRects || staged.clearRects.size() > MaxRects - rectCount_ ||
          staged.clearRects.size() > std::numeric_limits<std::uint32_t>::max())
        return false;
      slot.clearRects = {.offset = 0u,
                         .count = static_cast<std::uint32_t>(staged.clearRects.size())};
      rectCount_ += staged.clearRects.size();
    }
    return true;
  }

  bool copySparsePlan(const auto& prepared) noexcept {
    // The private authority has already proved the active-category quota and
    // unchanged destination frontier. This first adjacent claim publishes only
    // sparse logical counts; record/handle/payload emission frontiers remain
    // untouched until materialization and cacheEmissionMetrics.
    const auto& quota = prepared.sparseLayout.quotaDeltas;
    if (!forEachPreparedSparseQuota(prepared.sparseLayout,
                                    [&](std::size_t kind, std::uint32_t count) noexcept {
                                      if (kind >= quota.size()) return false;
                                      sparseCounts_.values[kind] += static_cast<std::size_t>(count);
                                      return true;
                                    })) {
      lastAdmissionFailure_ = AdmissionFailure::SparseArena;
      return false;
    }
    // Binding acquisition is fused into the canonical serializer below. The
    // pure preparation walk above remains the sole source qualification pass;
    // this method only claims logical quotas and leaves no second binding
    // traversal between preparation and emission.
    return true;
  }

  void claimCompactVariableQuota(const auto& prepared) noexcept {
    // Compact plans serialize these borrowed ranges directly from the plan;
    // only the aggregate logical quota is committed. Do not populate the
    // seven logical range fields or their six constant headers in staging.
    // The authority binds the semantic frontier and the prepared delta. The
    // physical payload bounds are still checked by materialization; this
    // assignment only publishes the already-proven logical quota.
    semanticBytes_ += prepared.sparseLayout.semanticDelta;
  }

  bool copyPreparedCompactSparseAndVariable(const PeSemanticSparsePlanRecordInput& input,
                                            const auto& prepared,
                                            const PreparedAppendAuthority& authority) noexcept {
    // These two logical claims are adjacent and callback-free. Bind the source
    // once, then publish sparse counts followed by semantic bytes; the later
    // serializer and emission-metric publication retain their own
    // requalification checks.
    if (!authority.bindsSource(input, prepared, *this) || !prepared.sparseLayout.valid)
      return false;
    if (!copySparsePlan(prepared)) return false;
    claimCompactVariableQuota(prepared);
    return true;
  }

  template <PeSemanticRecordInputLike Input>
  bool copyPreparedSparseAndVariable(const Input& input, PeSemanticRecordSlot& slot,
                                     const auto& prepared,
                                     const PreparedAppendAuthority& authority) noexcept {
    (void)authority;
    if (!copySparse(input, slot, prepared)) return false;
    if (!copyVariablePayloads(input, slot)) {
      lastAdmissionFailure_ = AdmissionFailure::VariablePayload;
      return false;
    }
    return true;
  }

  bool copyPreparedSparseAndVariable(const PeSemanticConstantRecordInput& input,
                                     PeSemanticConstantRecordStaging& slot,
                                     const PeSemanticPreparedConstantRecord&,
                                     const PreparedAppendAuthority&) noexcept {
    (void)slot;
    if (appendLogicalBytes(input.constantBytes)) return true;
    lastAdmissionFailure_ = AdmissionFailure::VariablePayload;
    return false;
  }

  bool copyPreparedSparseAndVariable(const PeSemanticSparsePlanRecordInput& input,
                                     PeSemanticSparsePlanRecordStaging&, const auto& prepared,
                                     const PreparedAppendAuthority& authority) noexcept {
    if (!copyPreparedCompactSparseAndVariable(input, prepared, authority)) {
      if (lastAdmissionFailure_ == AdmissionFailure::None)
        lastAdmissionFailure_ = AdmissionFailure::Sparse;
      return false;
    }
    return true;
  }

  bool copyBindingSparse(const SparseStateInput& s, PeSemanticRecordSlot& slot,
                         const auto& prepared) noexcept {
    // The small per-family routines below only store occurrence-qualified
    // locators. They validate the source's kind before asking the retainer for
    // a pin, so an invalid/foreign binding cannot leak a retain; the wire row
    // itself is written directly from the borrowed source during materialize.
    const bool sparseProducer = isPeSemanticSparseProducer(prepared.producer);
    const auto& quota =
        sparseProducer ? prepared.sparseLayout.quotaDeltas : prepared.plan.sparseCounts;
    if (s.textures.size() != quota[kTextures] || s.streams.size() != quota[kStreams] ||
        s.shaders.size() != quota[kShaders] || s.vertexInputs.size() != quota[kVertexInputs] ||
        s.indexBuffers.size() != quota[kIndexBuffers] ||
        s.renderTargets.size() != quota[kRenderTargets] ||
        s.depthStencils.size() != quota[kDepthStencils]) {
      return false;
    }
    if (!copyTextures(s.textures, slot, prepared)) {
      lastAdmissionFailure_ = AdmissionFailure::SparseTextures;
      return false;
    }
    if (!copyStreams(s.streams, slot, prepared)) {
      lastAdmissionFailure_ = AdmissionFailure::SparseStreams;
      return false;
    }
    if (!copyShaders(s.shaders, slot, prepared)) {
      lastAdmissionFailure_ = AdmissionFailure::SparseShaders;
      return false;
    }
    if (!copyVertexInputs(s.vertexInputs, slot, prepared)) {
      lastAdmissionFailure_ = AdmissionFailure::SparseVertexInputs;
      return false;
    }
    if (!copyIndexBuffers(s.indexBuffers, slot, prepared)) {
      lastAdmissionFailure_ = AdmissionFailure::SparseIndexBuffers;
      return false;
    }
    if (!copyRenderTargets(s.renderTargets, slot, prepared)) {
      lastAdmissionFailure_ = AdmissionFailure::SparseRenderTargets;
      return false;
    }
    if (!copyDepthStencils(s.depthStencils, slot, prepared)) {
      lastAdmissionFailure_ = AdmissionFailure::SparseDepthStencils;
      return false;
    }
    return true;
  }

  bool copyTextures(std::span<const SparseBindingInput<D9CCommandChunkWireTextureBinding>> source,
                    PeSemanticRecordSlot& slot, const auto& prepared) noexcept {
    if (source.size() > MaxSparseValues - sparseCounts_.values[kTextures]) return false;
    const auto start = sparseCounts_.values[kTextures];
    for (std::size_t occurrence = 0u; occurrence < source.size(); ++occurrence) {
      const auto& item = source[occurrence];
      const auto& locator = prepared.bindingOccurrences
                                .values[prepared.bindingOccurrences.ranges[0].offset + occurrence];
      if (locator.occurrence != occurrence ||
          locator.wireValid != static_cast<bool>(item.wire.valid) ||
          (locator.wireValid && locator.hasPin != (item.object.object != nullptr)))
        return false;
      if (item.wire.valid) {
        auto ref = TextureRef{};
        if (!typedOptionalRef(item.object, ref)) return false;
        if (ref.object) {
          std::uint32_t pin = kPeSemanticNoSlot;
          std::uint32_t wireIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
          if (!ref.valid() || locator.mappingOrdinal >= prepared.identityWitness.count ||
              !pinPrepared<D9CTexture, PeSemanticTextureIdentity>(
                  ref, storage_->textures, textureCount_, pin, prepared, retainTextureFn(),
                  &wireIndex, &prepared.identityWitness.entries[locator.mappingOrdinal]) ||
              prepared.identityWitness.entries[locator.mappingOrdinal].pin != pin ||
              prepared.identityWitness.entries[locator.mappingOrdinal].wireIndex != wireIndex)
            return false;
        }
      }
      ++sparseCounts_.values[kTextures];
    }
    slot.textures = {.offset = static_cast<std::uint32_t>(start),
                     .count = static_cast<std::uint32_t>(source.size())};
    return true;
  }

  bool copyStreams(std::span<const SparseBindingInput<D9CCommandChunkWireStreamBinding>> source,
                   PeSemanticRecordSlot& slot, const auto& prepared) noexcept {
    if (source.size() > MaxSparseValues - sparseCounts_.values[kStreams]) return false;
    const auto start = sparseCounts_.values[kStreams];
    for (std::size_t occurrence = 0u; occurrence < source.size(); ++occurrence) {
      const auto& item = source[occurrence];
      const auto& locator = prepared.bindingOccurrences
                                .values[prepared.bindingOccurrences.ranges[1].offset + occurrence];
      if (locator.occurrence != occurrence ||
          locator.wireValid != static_cast<bool>(item.wire.valid) ||
          (locator.wireValid && locator.hasPin != (item.object.object != nullptr)))
        return false;
      if (item.wire.valid) {
        auto ref = BufferRef{};
        if (!typedOptionalRef(item.object, ref)) return false;
        if (ref.object) {
          std::uint32_t pin = kPeSemanticNoSlot;
          std::uint32_t wireIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
          if (!ref.valid() || locator.mappingOrdinal >= prepared.identityWitness.count ||
              !pinPrepared<D9CBuffer, PeSemanticBufferIdentity>(
                  ref, storage_->buffers, bufferCount_, pin, prepared, retainBufferFn(), &wireIndex,
                  &prepared.identityWitness.entries[locator.mappingOrdinal]) ||
              prepared.identityWitness.entries[locator.mappingOrdinal].pin != pin ||
              prepared.identityWitness.entries[locator.mappingOrdinal].wireIndex != wireIndex)
            return false;
        }
      }
      ++sparseCounts_.values[kStreams];
    }
    slot.streams = {.offset = static_cast<std::uint32_t>(start),
                    .count = static_cast<std::uint32_t>(source.size())};
    return true;
  }

  bool copyShaders(std::span<const SparseBindingInput<D9CCommandChunkWireShaderBinding>> source,
                   PeSemanticRecordSlot& slot, const auto& prepared) noexcept {
    if (source.size() > MaxSparseValues - sparseCounts_.values[kShaders]) return false;
    const auto start = sparseCounts_.values[kShaders];
    for (std::size_t occurrence = 0u; occurrence < source.size(); ++occurrence) {
      const auto& item = source[occurrence];
      const auto& locator = prepared.bindingOccurrences
                                .values[prepared.bindingOccurrences.ranges[2].offset + occurrence];
      if (locator.occurrence != occurrence ||
          locator.wireValid != static_cast<bool>(item.wire.valid) ||
          (locator.wireValid && locator.hasPin != (item.object.object != nullptr)))
        return false;
      if (item.wire.valid) {
        auto ref = ShaderRef{};
        if (!typedOptionalRef(item.object, ref)) return false;
        if (ref.object) {
          std::uint32_t pin = kPeSemanticNoSlot;
          std::uint32_t wireIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
          if (!ref.valid() || locator.mappingOrdinal >= prepared.identityWitness.count ||
              !pinPrepared<D9CShader, PeSemanticShaderIdentity>(
                  ref, storage_->shaders, shaderCount_, pin, prepared, retainShaderFn(), &wireIndex,
                  &prepared.identityWitness.entries[locator.mappingOrdinal]) ||
              prepared.identityWitness.entries[locator.mappingOrdinal].pin != pin ||
              prepared.identityWitness.entries[locator.mappingOrdinal].wireIndex != wireIndex)
            return false;
        }
      }
      ++sparseCounts_.values[kShaders];
    }
    slot.shaders = {.offset = static_cast<std::uint32_t>(start),
                    .count = static_cast<std::uint32_t>(source.size())};
    return true;
  }

  bool copyVertexInputs(std::span<const SparseBindingInput<D9CCommandChunkWireVertexInput>> source,
                        PeSemanticRecordSlot& slot, const auto& prepared) noexcept {
    if (source.size() > MaxSparseValues - sparseCounts_.values[kVertexInputs]) return false;
    const auto start = sparseCounts_.values[kVertexInputs];
    for (std::size_t occurrence = 0u; occurrence < source.size(); ++occurrence) {
      const auto& item = source[occurrence];
      const auto& locator = prepared.bindingOccurrences
                                .values[prepared.bindingOccurrences.ranges[3].offset + occurrence];
      if (locator.occurrence != occurrence ||
          locator.wireValid != static_cast<bool>(item.wire.valid) ||
          (locator.wireValid && locator.hasPin != (item.object.object != nullptr)))
        return false;
      if (item.wire.valid && item.wire.kind == D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION) {
        auto ref = DeclarationRef{};
        if (!typedOptionalRef(item.object, ref)) return false;
        if (ref.object) {
          std::uint32_t pin = kPeSemanticNoSlot;
          std::uint32_t wireIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
          if (!ref.valid() || locator.mappingOrdinal >= prepared.identityWitness.count ||
              !pinPrepared<D9CVertexDecl, PeSemanticDeclarationIdentity>(
                  ref, storage_->declarations, declarationCount_, pin, prepared,
                  retainDeclarationFn(), &wireIndex,
                  &prepared.identityWitness.entries[locator.mappingOrdinal]) ||
              prepared.identityWitness.entries[locator.mappingOrdinal].pin != pin ||
              prepared.identityWitness.entries[locator.mappingOrdinal].wireIndex != wireIndex)
            return false;
        }
      } else if (item.wire.valid && item.wire.kind == D9C_COMMAND_CHUNK_VERTEX_INPUT_FVF &&
                 item.object.object) {
        return false;
      }
      ++sparseCounts_.values[kVertexInputs];
    }
    slot.vertexInputs = {.offset = static_cast<std::uint32_t>(start),
                         .count = static_cast<std::uint32_t>(source.size())};
    return true;
  }

  bool copyIndexBuffers(std::span<const SparseBindingInput<D9CCommandChunkWireIndexBinding>> source,
                        PeSemanticRecordSlot& slot, const auto& prepared) noexcept {
    if (source.size() > MaxSparseValues - sparseCounts_.values[kIndexBuffers]) return false;
    const auto start = sparseCounts_.values[kIndexBuffers];
    for (std::size_t occurrence = 0u; occurrence < source.size(); ++occurrence) {
      const auto& item = source[occurrence];
      const auto& locator = prepared.bindingOccurrences
                                .values[prepared.bindingOccurrences.ranges[4].offset + occurrence];
      if (locator.occurrence != occurrence ||
          locator.wireValid != static_cast<bool>(item.wire.valid) ||
          (locator.wireValid && locator.hasPin != (item.object.object != nullptr)))
        return false;
      if (item.wire.valid) {
        auto ref = BufferRef{};
        if (!typedOptionalRef(item.object, ref)) return false;
        if (ref.object) {
          std::uint32_t pin = kPeSemanticNoSlot;
          std::uint32_t wireIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
          if (!ref.valid() || locator.mappingOrdinal >= prepared.identityWitness.count ||
              !pinPrepared<D9CBuffer, PeSemanticBufferIdentity>(
                  ref, storage_->buffers, bufferCount_, pin, prepared, retainBufferFn(), &wireIndex,
                  &prepared.identityWitness.entries[locator.mappingOrdinal]) ||
              prepared.identityWitness.entries[locator.mappingOrdinal].pin != pin ||
              prepared.identityWitness.entries[locator.mappingOrdinal].wireIndex != wireIndex)
            return false;
        }
      }
      ++sparseCounts_.values[kIndexBuffers];
    }
    slot.indexBuffers = {.offset = static_cast<std::uint32_t>(start),
                         .count = static_cast<std::uint32_t>(source.size())};
    return true;
  }

  bool copyRenderTargets(
      std::span<const SparseBindingInput<D9CCommandChunkWireRenderTargetBinding>> source,
      PeSemanticRecordSlot& slot, const auto& prepared) noexcept {
    if (source.size() > MaxSparseValues - sparseCounts_.values[kRenderTargets]) return false;
    const auto start = sparseCounts_.values[kRenderTargets];
    for (std::size_t occurrence = 0u; occurrence < source.size(); ++occurrence) {
      const auto& item = source[occurrence];
      const auto& locator = prepared.bindingOccurrences
                                .values[prepared.bindingOccurrences.ranges[5].offset + occurrence];
      if (locator.occurrence != occurrence ||
          locator.wireValid != static_cast<bool>(item.wire.valid) ||
          (locator.wireValid && locator.hasPin != (item.object.object != nullptr)))
        return false;
      if (item.wire.valid) {
        auto ref = SurfaceRef{};
        if (!typedOptionalRef(item.object, ref)) return false;
        if (ref.object) {
          std::uint32_t pin = kPeSemanticNoSlot;
          std::uint32_t wireIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
          if (!ref.valid() || locator.mappingOrdinal >= prepared.identityWitness.count ||
              !pinPrepared<D9CSurface, PeSemanticSurfaceIdentity>(
                  ref, storage_->surfaces, surfaceCount_, pin, prepared, retainSurfaceFn(),
                  &wireIndex, &prepared.identityWitness.entries[locator.mappingOrdinal]) ||
              prepared.identityWitness.entries[locator.mappingOrdinal].pin != pin ||
              prepared.identityWitness.entries[locator.mappingOrdinal].wireIndex != wireIndex)
            return false;
        }
      }
      ++sparseCounts_.values[kRenderTargets];
    }
    slot.renderTargets = {.offset = static_cast<std::uint32_t>(start),
                          .count = static_cast<std::uint32_t>(source.size())};
    return true;
  }

  bool copyDepthStencils(
      std::span<const SparseBindingInput<D9CCommandChunkWireDepthStencilBinding>> source,
      PeSemanticRecordSlot& slot, const auto& prepared) noexcept {
    if (source.size() > MaxSparseValues - sparseCounts_.values[kDepthStencils]) return false;
    const auto start = sparseCounts_.values[kDepthStencils];
    for (std::size_t occurrence = 0u; occurrence < source.size(); ++occurrence) {
      const auto& item = source[occurrence];
      const auto& locator = prepared.bindingOccurrences
                                .values[prepared.bindingOccurrences.ranges[6].offset + occurrence];
      if (locator.occurrence != occurrence ||
          locator.wireValid != static_cast<bool>(item.wire.valid) ||
          (locator.wireValid && locator.hasPin != (item.object.object != nullptr)))
        return false;
      if (item.wire.valid) {
        auto ref = SurfaceRef{};
        if (!typedOptionalRef(item.object, ref)) return false;
        if (ref.object) {
          std::uint32_t pin = kPeSemanticNoSlot;
          std::uint32_t wireIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
          if (!ref.valid() || locator.mappingOrdinal >= prepared.identityWitness.count ||
              !pinPrepared<D9CSurface, PeSemanticSurfaceIdentity>(
                  ref, storage_->surfaces, surfaceCount_, pin, prepared, retainSurfaceFn(),
                  &wireIndex, &prepared.identityWitness.entries[locator.mappingOrdinal]) ||
              prepared.identityWitness.entries[locator.mappingOrdinal].pin != pin ||
              prepared.identityWitness.entries[locator.mappingOrdinal].wireIndex != wireIndex)
            return false;
        }
      }
      ++sparseCounts_.values[kDepthStencils];
    }
    slot.depthStencils = {.offset = static_cast<std::uint32_t>(start),
                          .count = static_cast<std::uint32_t>(source.size())};
    return true;
  }

  // Typed retain functors keep the owner API free of type-erased object sinks.
  auto retainSurfaceFn() noexcept {
    return [this](D9CSurface* p, D3D9PePendingCommandRetainer::Acquired& acquired) {
      return retainer_.retainSurface(p, acquired, warmRetainerCapacity);
    };
  }
  auto retainTextureFn() noexcept {
    return [this](D9CTexture* p, D3D9PePendingCommandRetainer::Acquired& acquired) {
      return retainer_.retainTexture(p, acquired, warmRetainerCapacity);
    };
  }
  auto retainBufferFn() noexcept {
    return [this](D9CBuffer* p, D3D9PePendingCommandRetainer::Acquired& acquired) {
      return retainer_.retainBuffer(p, acquired, warmRetainerCapacity);
    };
  }
  auto retainShaderFn() noexcept {
    return [this](D9CShader* p, D3D9PePendingCommandRetainer::Acquired& acquired) {
      return retainer_.retainShader(p, acquired, warmRetainerCapacity);
    };
  }
  auto retainDeclarationFn() noexcept {
    return [this](D9CVertexDecl* p, D3D9PePendingCommandRetainer::Acquired& acquired) {
      return retainer_.retainVdecl(p, acquired, warmRetainerCapacity);
    };
  }
  auto retainQueryFn() noexcept {
    return [this](D9CQuery* p, D3D9PePendingCommandRetainer::Acquired& acquired) {
      return retainer_.retainQuery(p, acquired, warmRetainerCapacity);
    };
  }

  std::size_t surfaceCount_ = 0u;
  std::size_t textureCount_ = 0u;
  std::size_t bufferCount_ = 0u;
  std::size_t shaderCount_ = 0u;
  std::size_t declarationCount_ = 0u;
  std::size_t queryCount_ = 0u;

  std::unique_ptr<Storage> storage_;
  bool ready_ = false;
  D3D9PePendingCommandRetainer retainer_{MaxPins};
  D3D9PePendingCommandRetainer::Acquired retainedCheckpoint_{};
  std::size_t recordCount_ = 0u;
  std::size_t semanticBytes_ = 0u;
  // Cached emission frontiers are updated with each admission and restored by
  // rollback. They are intentionally separate from semanticBytes_, which is
  // the preserved logical variable-byte quota, not physical wire payload size.
  std::size_t emissionHandleCount_ = 0u;
  std::size_t emissionPayloadBytes_ = 0u;
  std::size_t rectCount_ = 0u;
  bool hasPresent_ = false;
  bool hasReadback_ = false;
  bool hasQueryIssue_ = false;
  std::size_t lastClearedBytes_ = 0u;
  std::uint32_t pinIndexGeneration_ = 1u;
  SparseCounts sparseCounts_{};
  std::uint64_t settledChunks_ = 0u;
  std::uint64_t lastSourceOrdinal_ = 0u;
  AdmissionFailure lastAdmissionFailure_ = AdmissionFailure::None;
  std::uint64_t lastRecordOrdinal_ = 0u;
  PeSemanticOwnerPhaseObserver* phaseObserver_ = nullptr;
  dxmt9::core::CopyMaterializationLedger* admissionLedger_ = nullptr;
  mutable dxmt9::core::CopyMaterializationLedger* exactWireLedger_ = nullptr;
  mutable std::size_t exactWireRetainedBytes_ = 0u;
  std::byte* directSlotBase_ = nullptr;
  std::size_t directSlotCapacity_ = 0u;
  std::uint32_t directSlotIndex_ = D9C_SHARED_QUERY_INVALID_SLOT;
};

// Bind the cold all-family refinement ledger to the exact immutable bytes
// emitted by the production owner. This is intentionally owner-generic so the
// native bounded owner uses the same relation as the 256-record production
// alias; compatibility builders do not participate.
template <typename Owner>
bool projectLastCommittedSemanticRecord(const Owner& owner,
                                        PeAllFamilySemanticTokenLedger& observer) noexcept {
  if (owner.size() == 0u) return false;
  PeSemanticExactFixedEmission emission{};
  if (!owner.emitExactFixed(emission) || !emission.valid()) return false;

  const auto& slot = owner.record(owner.size() - 1u);
  const auto& header = emission.transport.header;
  const auto recordIndex = header.recordCount - 1u;
  const auto recordOffset =
      static_cast<std::size_t>(header.recordTableOffset) +
      static_cast<std::size_t>(recordIndex) * sizeof(D9CCommandChunkWireRecordHeader);
  if (header.recordCount == 0u || recordOffset > emission.wire.size() ||
      sizeof(D9CCommandChunkWireRecordHeader) > emission.wire.size() - recordOffset) {
    return false;
  }
  D9CCommandChunkWireRecordHeader record{};
  std::memcpy(&record, emission.wire.data() + recordOffset, sizeof(record));
  if (record.type != slot.recordType || record.payloadSize == 0u ||
      record.payloadOffset > header.payloadArenaSize ||
      record.payloadSize > header.payloadArenaSize - record.payloadOffset ||
      record.firstHandle > header.handleCount ||
      record.handleCount > header.handleCount - record.firstHandle) {
    return false;
  }
  const auto payloadOffset =
      static_cast<std::size_t>(header.payloadArenaOffset) + record.payloadOffset;
  if (payloadOffset > emission.wire.size() ||
      record.payloadSize > emission.wire.size() - payloadOffset) {
    return false;
  }
  const PeSemanticByteRange range{
      .offset = record.payloadOffset,
      .length = record.payloadSize,
  };
  if (!observer.beginIdentityProjection(slot.sourceOrdinal, slot.recordOrdinal, range)) {
    return false;
  }
  for (std::uint32_t identityOrdinal = 0u; identityOrdinal < record.handleCount;
       ++identityOrdinal) {
    const auto handleIndex = record.firstHandle + identityOrdinal;
    const auto handleOffset =
        static_cast<std::size_t>(header.handleTableOffset) +
        static_cast<std::size_t>(handleIndex) * sizeof(D9CCommandChunkWireHandleEntry);
    if (handleOffset > emission.wire.size() ||
        sizeof(D9CCommandChunkWireHandleEntry) > emission.wire.size() - handleOffset) {
      return false;
    }
    D9CCommandChunkWireHandleEntry identity{};
    std::memcpy(&identity, emission.wire.data() + handleOffset, sizeof(identity));
    if (!observer.observeIdentity({
            .sourceOrdinal = slot.sourceOrdinal,
            .recordOrdinal = slot.recordOrdinal,
            .recordWireRange = range,
            .identityOrdinal = identityOrdinal,
            .kind = identity.kind,
            .generation = identity.generation,
            .objectId = identity.objectId,
        })) {
      return false;
    }
  }
  if (!observer.finishIdentityProjection(record.handleCount)) return false;
  return observer.accept({
             .recordType = slot.recordType,
             .sourceOrdinal = slot.sourceOrdinal,
             .recordOrdinal = slot.recordOrdinal,
             .wireRange = range,
             .exactValue = emission.wire.subspan(payloadOffset, record.payloadSize),
             .exactIdentityCount = record.handleCount,
             .exactIdentitiesValid = true,
         }) == PeSemanticProjectionAction::Accept;
}

// CapacityPre needs a current payload frontier even before the first record.
// An empty owner has no emit-ready chunk, so emissionMetrics() correctly
// returns false there; for cadence purposes that same state is the valid zero
// frontier. Keep this distinction shared by production and native tests.
template <typename Owner>
bool resolvePeSemanticCadenceFrontier(const Owner& owner, std::size_t& handles,
                                      std::size_t& payload) noexcept {
  handles = payload = 0u;
  if (owner.size() == 0u) return true;
  PeSemanticEmissionFrontier frontier{};
  if (!owner.emissionFrontier(frontier)) return false;
  handles = frontier.handleCount;
  payload = frontier.payloadBytes;
  return true;
}

template <typename Owner>
bool resolvePeSemanticCadenceMetrics(const Owner& owner, std::size_t& handles, std::size_t& payload,
                                     std::size_t& wire) noexcept {
  handles = payload = wire = 0u;
  return owner.size() == 0u || owner.emissionMetrics(handles, payload, wire);
}

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues, typename LedgerAccess>
bool appendOwnedRecord(PeSemanticBatchOwner<MaxRecords, MaxPins, MaxSemanticBytes, MaxRects,
                                            MaxSparseValues, LedgerAccess>& owner,
                       const PeSemanticRecordInput& input) noexcept {
  return owner.appendOwnedRecord(input);
}

// The old Present/Readback candidate remains a call-local pilot.  It is not a
// chunk owner and must not be used as the all-family semantic owner.
static_assert(static_cast<std::size_t>(PeSemanticProducerKind::Count) == 23u);

}  // namespace dxmt9::d3d9::pe
