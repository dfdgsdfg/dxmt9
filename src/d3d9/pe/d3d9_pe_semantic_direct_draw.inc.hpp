// Included inside class PeSemanticBatchOwner in d3d9_pe_semantic_owner.hpp.
  // Zero-delta fast path for DrawPrimitive / DrawIndexedPrimitive when no hot
  // states, constants, streams, or (for indexed draws) index buffer need
  // emitting in the destination chunk. Emits an exact zero-section
  // D9CCommandChunkWireDrawHeader record without materializing
  // PeSemanticProductionCompactPreparedRecord or identity witnesses.
  bool tryAppendZeroDeltaDrawRecord(PeSemanticProducerKind producer, std::uint32_t recordType,
                                    const D9CCommandChunkWireDrawHeader& drawHeader,
                                    std::uint64_t sourceOrdinal,
                                    std::uint64_t recordOrdinal) noexcept {
    lastAdmissionFailure_ = AdmissionFailure::None;
      if (!ready_) {
        lastAdmissionFailure_ = AdmissionFailure::Unavailable;
        return false;
      }
      if ((producer != PeSemanticProducerKind::DrawPrimitive &&
           producer != PeSemanticProducerKind::DrawIndexedPrimitive) ||
          (producer == PeSemanticProducerKind::DrawPrimitive &&
           recordType != D9C_COMMAND_RECORD_DRAW_PRIMITIVE) ||
          (producer == PeSemanticProducerKind::DrawIndexedPrimitive &&
           recordType != D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE)) {
        lastAdmissionFailure_ = AdmissionFailure::Header;
        return false;
      }
      const auto* const rule = recordRule(recordType);
      if (sourceOrdinal == 0u || recordOrdinal == 0u || rule == nullptr) {
        lastAdmissionFailure_ = AdmissionFailure::Header;
        return false;
      }
      if (recordCount_ >= MaxRecords || recordCount_ >= Storage::maxWireRecords) {
        lastAdmissionFailure_ = AdmissionFailure::Capacity;
        return false;
      }
      if (!validAdmissionEnvelope(producer, recordType, D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
                                  sourceOrdinal, recordOrdinal, rule, true)) {
        lastAdmissionFailure_ = AdmissionFailure::Header;
        return false;
      }
      constexpr std::size_t kPayloadBytes = sizeof(D9CCommandChunkWireDrawHeader);
      std::size_t aligned = 0u;
      if (emissionHandleCount_ > Storage::maxWireHandles ||
          !alignEmission(emissionPayloadBytes_, rule->payloadAlignment, aligned) ||
          aligned > Storage::maxWirePayloadBytes ||
          kPayloadBytes > Storage::maxWirePayloadBytes - aligned ||
          aligned > std::numeric_limits<std::uint32_t>::max() ||
          kPayloadBytes > std::numeric_limits<std::size_t>::max() - aligned) {
        lastAdmissionFailure_ = AdmissionFailure::Capacity;
        return false;
      }
      const auto nextPayload = aligned + kPayloadBytes;
      if (nextPayload > std::numeric_limits<std::uint32_t>::max() ||
          !fitsStagedWire(emissionHandleCount_, nextPayload)) {
        lastAdmissionFailure_ = AdmissionFailure::Capacity;
        return false;
      }
      if (!ensureDirectSlotFitsBeforeWrite(recordCount_ + 1u, emissionHandleCount_, nextPayload)) {
        lastAdmissionFailure_ = AdmissionFailure::Capacity;
        return false;
      }
      const auto layout =
          planExactCommandChunkLayout(static_cast<std::uint32_t>(recordCount_ + 1u),
                                      static_cast<std::uint32_t>(emissionHandleCount_),
                                      static_cast<std::uint32_t>(nextPayload));
      if (!layout.valid() || layout.totalBytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES) {
        lastAdmissionFailure_ = AdmissionFailure::Capacity;
        return false;
      }
      std::byte* const arenaBase = payloadArenaPtr();
      if (aligned > emissionPayloadBytes_) {
        std::fill_n(arenaBase + emissionPayloadBytes_, aligned - emissionPayloadBytes_,
                    std::byte{0});
      }
      D9CCommandChunkWireDrawHeader wireHeader = drawHeader;
      wireHeader.flags = 0u;
      wireHeader.sectionCount = 0u;
      wireHeader.sectionTableOffset = static_cast<std::uint32_t>(sizeof(wireHeader));
      wireHeader.sectionPayloadOffset = static_cast<std::uint32_t>(sizeof(wireHeader));
      wireHeader.reserved0 = 0u;
      std::memcpy(arenaBase + aligned, &wireHeader, kPayloadBytes);
      storage_->wireRecords[recordCount_] = {
          .type = recordType,
          .flags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
          .payloadOffset = static_cast<std::uint32_t>(aligned),
          .payloadSize = static_cast<std::uint32_t>(kPayloadBytes),
          .firstHandle = static_cast<std::uint32_t>(emissionHandleCount_),
          .handleCount = 0u,
          .reserved0 = 0u,
          .reserved1 = 0u,
      };
      storage_->records[recordCount_] = {
          .producer = producer,
          .recordType = recordType,
          .recordFlags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
          .sourceOrdinal = sourceOrdinal,
          .recordOrdinal = recordOrdinal,
      };
      ++recordCount_;
      emissionPayloadBytes_ = nextPayload;
      lastSourceOrdinal_ = sourceOrdinal;
      lastRecordOrdinal_ = recordOrdinal;
      return true;
  }

  struct PeDirectSparseDrawReceipt {
    std::uint32_t emittedStreamMask = 0u;
    bool hasIndexedReceipt = false;
    std::uint64_t indexedReceiptWire = 0u;
    bool indexedReceiptBound = false;
  };

  // Unified single-pass draw serializer for DrawPrimitive / DrawIndexedPrimitive /
  // DrawPrimitiveUP / DrawIndexedPrimitiveUP (all 25 canonical sections).
  // Deduplicates handles within the record, resolves warm pins in pinIndex_,
  // retains new pins atomically, and writes canonicalPayload + wireHandles +
  struct DirectDrawConstRangeDesc {
    std::uint16_t sectionKind;
    std::uint16_t elemSize;
    ConstShadow* shadow;
    std::uint32_t startRegister;
    std::uint32_t registerCount;
    std::size_t regBytes;
    bool active;
  };

  struct DirectDrawSlowParams {
    PeSemanticProducerKind producer;
    std::uint32_t recordType;
    const D9CCommandChunkWireDrawHeader* drawHeader;
    PeHotStateShadow* shadow;
    PeConstShadowBlock* constants;
    const PeBindingView* bindings;
    const PeDrawPayloads* upPayloads;
    std::span<const D9CCommandChunkWireUmaConstBank> umaConstBanks;
    const DirectDrawConstRangeDesc* constDescs;
    std::uint64_t sourceOrdinal;
    std::uint64_t recordOrdinal;
    std::uint64_t ibWire;
    std::size_t aligned;
    std::size_t sectionTableOffset;
    std::size_t sectionPayloadOffset;
    std::size_t recordPayloadBytes;
    std::size_t nextPayload;
    std::size_t constSemanticBytes;
    std::size_t upSemanticBytes;
    std::size_t upIdxBytes;
    std::size_t upVtxBytes;
    std::size_t upPadBetween;
    std::size_t umaPadBefore;
    std::size_t umaBankBytes;
    std::size_t rsCount;
    std::size_t texCount;
    std::size_t streamCount;
    std::size_t shaderCount;
    std::size_t viCount;
    std::size_t ibCount;
    std::size_t rtCount;
    std::size_t dsCount;
    std::size_t vpCount;
    std::size_t scCount;
    std::size_t matCount;
    std::size_t cpCount;
    std::size_t tssCount;
    std::size_t smpCount;
    std::size_t tfCount;
    std::size_t ltCount;
    std::size_t leCount;
    std::uint32_t sectionCount;
    std::uint32_t texMask;
    std::uint32_t streamMask;
    std::uint32_t shaderMask;
    std::uint32_t vertexInputKind;
    std::uint32_t rtMask;
    std::uint32_t cpMask;
    std::uint32_t ltMask;
    std::uint32_t leMask;
    bool vertexInput;
    bool emitIndex;
    bool ibBound;
    bool hasHandles;
    bool anyCold;
  };

  struct DirectWireHandleScratch {
    std::array<D9CCommandChunkWireHandleEntry, kPeSemanticMaxBindingOccurrences> localHandles;
    std::array<const void*, kPeSemanticMaxBindingOccurrences> localObjects;
    std::array<std::uint32_t*, kPeSemanticMaxBindingOccurrences> assignedPinWireIndices;
    std::uint32_t localHandleCount = 0u;
    std::uint32_t assignedPinWireCount = 0u;
    bool capacityRejected = false;
  };

  static void clearUmaConstDirtyBatch(
      PeConstShadowBlock& constants,
      std::span<const D9CCommandChunkWireUmaConstBank> umaConstBanks) noexcept {
    if (umaConstBanks.empty()) return;
    bool vsNeedsRecompute = false;
    bool psNeedsRecompute = false;
    for (const auto& ub : umaConstBanks) {
      auto& sh = (ub.stage == 0u) ? constants.vsConstF : constants.psConstF;
      const std::uint32_t start = dxmt9::d3d9::umaBankStartReg(ub.stage, ub.bank);
      const bool needsRecompute = sh.clearDirtyBitsNoRecompute(start, start + ub.regCount);
      if (ub.stage == 0u) {
        vsNeedsRecompute = vsNeedsRecompute || needsRecompute;
      } else {
        psNeedsRecompute = psNeedsRecompute || needsRecompute;
      }
    }
    if (vsNeedsRecompute) constants.vsConstF.recomputeDirtyBounds();
    if (psNeedsRecompute) constants.psConstF.recomputeDirtyBounds();
  }

  // Single non-templated wire-handle acquisition helper shared across all 5
  // resource kinds, replacing 5 duplicated ~700-instruction template lambdas.
  [[gnu::noinline]] bool acquireWireHandleUnified(const PeWireObjectRef& ref,
                                                  DirectWireHandleScratch& scratch,
                                                  bool dedupChunkHandles,
                                                  std::uint32_t& outWireIndex) noexcept {
    if (ref.object == nullptr) {
      outWireIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
      return true;
    }
    if (!dedupChunkHandles) {
      for (std::uint32_t k = 0u; k < scratch.localHandleCount; ++k) {
        const auto& h = scratch.localHandles[k];
        if (h.kind == ref.identity.kind && h.generation == ref.identity.generation &&
            h.objectId == ref.identity.objectId) {
          if (scratch.localObjects[k] != ref.object) return false;
          outWireIndex = static_cast<std::uint32_t>(emissionHandleCount_ + k);
          return true;
        }
      }
    }

    std::uint32_t* existingWireIndexPtr = nullptr;
    auto resolvePin = [&]<typename Object, typename Identity, typename PinArray, typename Retain>(
                          PinArray& pins, std::size_t& pinCount, Retain retain) noexcept -> bool {
      auto& indexTable = pinIndex<Object, Identity>();
      bool found = false;
      std::size_t existingPin = 0u;
      if (!checkedPinHit(indexTable, pins, pinCount, ref.identity, ref.object, found,
                         existingPin)) {
        return false;
      }
      if (!found) {
        if (pinCount >= MaxPins ||
            (!retainer_.hasHeadroom(1u, warmRetainerCapacity) &&
             !retainer_.containsWireObject(ref.identity.kind, ref.object))) {
          scratch.capacityRejected = true;
          return false;
        }
        const Identity identity{.value = ref.identity};
        if (!retain(static_cast<Object*>(ref.object), retainedCheckpoint_)) {
          scratch.capacityRejected = !retainer_.hasHeadroom(1u, warmRetainerCapacity);
          return false;
        }
        existingPin = pinCount;
        pins[pinCount] = {.object = static_cast<Object*>(ref.object),
                          .identity = identity,
                          .chunkWireIndex = kPeSemanticNoSlot};
        if (!insertPinIndex(indexTable, ref.identity, static_cast<std::uint32_t>(existingPin),
                            pinIndexGeneration_)) {
          return false;
        }
        ++pinCount;
      }
      existingWireIndexPtr = &pins[existingPin].chunkWireIndex;
      return true;
    };

    bool pinOk = false;
    switch (ref.identity.kind) {
      case D9C_CHUNK_HANDLE_KIND_TEXTURE:
        pinOk = resolvePin.template operator()<D9CTexture, PeSemanticTextureIdentity>(
            storage_->textures, textureCount_, retainTextureFn());
        break;
      case D9C_CHUNK_HANDLE_KIND_BUFFER:
        pinOk = resolvePin.template operator()<D9CBuffer, PeSemanticBufferIdentity>(
            storage_->buffers, bufferCount_, retainBufferFn());
        break;
      case D9C_CHUNK_HANDLE_KIND_SHADER:
        pinOk = resolvePin.template operator()<D9CShader, PeSemanticShaderIdentity>(
            storage_->shaders, shaderCount_, retainShaderFn());
        break;
      case D9C_CHUNK_HANDLE_KIND_VERTEX_DECL:
        pinOk = resolvePin.template operator()<D9CVertexDecl, PeSemanticDeclarationIdentity>(
            storage_->declarations, declarationCount_, retainDeclarationFn());
        break;
      case D9C_CHUNK_HANDLE_KIND_SURFACE:
        pinOk = resolvePin.template operator()<D9CSurface, PeSemanticSurfaceIdentity>(
            storage_->surfaces, surfaceCount_, retainSurfaceFn());
        break;
      default:
        return false;
    }
    if (!pinOk) return false;

    if (dedupChunkHandles && *existingWireIndexPtr != kPeSemanticNoSlot) {
      outWireIndex = *existingWireIndexPtr;
      return true;
    }
    if (scratch.localHandleCount >= kPeSemanticMaxBindingOccurrences ||
        scratch.localHandleCount >= Storage::maxWireHandles - emissionHandleCount_) {
      scratch.capacityRejected = true;
      return false;
    }
    scratch.localHandles[scratch.localHandleCount] = {
        .kind = ref.identity.kind,
        .generation = ref.identity.generation,
        .objectId = ref.identity.objectId,
    };
    scratch.localObjects[scratch.localHandleCount] = ref.object;
    outWireIndex = static_cast<std::uint32_t>(emissionHandleCount_ + scratch.localHandleCount);
    if (dedupChunkHandles) {
      *existingWireIndexPtr = outWireIndex;
      scratch.assignedPinWireIndices[scratch.assignedPinWireCount++] = existingWireIndexPtr;
    }
    ++scratch.localHandleCount;
    return true;
  }

  // wireRecords in one pass.
  bool tryAppendDirectSparseDrawRecord(
      PeSemanticProducerKind producer, std::uint32_t recordType,
      const D9CCommandChunkWireDrawHeader& drawHeader, PeHotStateShadow& shadow,
      PeConstShadowBlock& constants, const PeBindingView& bindings, bool inlineConstDelta,
      std::uint32_t unretainedNonNullStreamMask, bool indexBufferKnown,
      std::uint64_t submittedIndexBufferWire, bool chunkRetainedIndexBuffer,
      std::uint64_t sourceOrdinal, std::uint64_t recordOrdinal,
      PeDirectSparseDrawReceipt& outReceipt, const PeDrawPayloads& upPayloads = {},
      std::uint32_t vsFloatConstLimit = 256u, std::uint32_t psFloatConstLimit = 224u,
      std::span<const D9CCommandChunkWireUmaConstBank> umaConstBanks = {},
      const PeConstDirtySummary* precomputedConsts = nullptr) noexcept {
    outReceipt = {};
    lastAdmissionFailure_ = AdmissionFailure::None;
      if (!ready_) {
        lastAdmissionFailure_ = AdmissionFailure::Unavailable;
        return false;
      }
      const bool validDrawPair = (producer == PeSemanticProducerKind::DrawPrimitive &&
                                  recordType == D9C_COMMAND_RECORD_DRAW_PRIMITIVE) ||
                                 (producer == PeSemanticProducerKind::DrawIndexedPrimitive &&
                                  recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE) ||
                                 (producer == PeSemanticProducerKind::DrawPrimitiveUp &&
                                  recordType == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP) ||
                                 (producer == PeSemanticProducerKind::DrawIndexedPrimitiveUp &&
                                  recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP);
      if (!validDrawPair) {
        lastAdmissionFailure_ = AdmissionFailure::Header;
        return false;
      }
      const bool isUp = recordType == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                        recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP;
      const bool isIndexedUp = recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP;
      constexpr std::uint32_t kAllTextures = (1u << D9C_DRAW_PACKET_MAX_TEXTURES) - 1u;
      constexpr std::uint32_t kAllStreams = (1u << D9C_DRAW_PACKET_MAX_STREAMS) - 1u;
      constexpr std::uint32_t kAllRts = (1u << D9C_DRAW_PACKET_MAX_RENDER_TARGETS) - 1u;
      const std::uint32_t texMask = shadow.pendingTextureMask() & kAllTextures;
      const std::uint32_t pendingStreamMask = shadow.pendingStreamMask() & kAllStreams;
      if (texMask == kAllTextures && pendingStreamMask == kAllStreams) {
        lastAdmissionFailure_ = AdmissionFailure::Header;
        return false;
      }
      const auto* const rule = recordRule(recordType);
      if (sourceOrdinal == 0u || recordOrdinal == 0u || rule == nullptr) {
        lastAdmissionFailure_ = AdmissionFailure::Header;
        return false;
      }
      if (recordCount_ >= MaxRecords || recordCount_ >= Storage::maxWireRecords) {
        lastAdmissionFailure_ = AdmissionFailure::Capacity;
        return false;
      }
      if (!validAdmissionEnvelope(producer, recordType, D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
                                  sourceOrdinal, recordOrdinal, rule, true)) {
        lastAdmissionFailure_ = AdmissionFailure::Header;
        return false;
      }

      const std::uint32_t addedStreamMask =
          isUp ? 0u : (unretainedNonNullStreamMask & kAllStreams & ~pendingStreamMask);
      for (std::uint32_t m = addedStreamMask; m != 0u; m &= m - 1u) {
        const std::uint32_t slot = static_cast<std::uint32_t>(std::countr_zero(m));
        if (bindings.streams[slot].buffer.object == nullptr) {
          lastAdmissionFailure_ = AdmissionFailure::Header;
          return false;
        }
      }

      const std::uint32_t catMask = shadow.pendingCategoryMask();
      const bool anyCold = (catMask & kPePendingCatColdMask) != 0u;

      const auto renderStates = shadow.pendingRenderStatesTyped();
      const std::size_t rsCount =
          ((catMask & kPePendingCatRenderStates) != 0u) ? renderStates.size() : 0u;
      const std::size_t texCount =
          (texMask != 0u) ? static_cast<std::size_t>(std::popcount(texMask)) : 0u;
      const std::uint32_t streamMask = isUp ? 0u : (pendingStreamMask | addedStreamMask);
      const std::size_t streamCount =
          (streamMask != 0u) ? static_cast<std::size_t>(std::popcount(streamMask)) : 0u;
      const std::uint32_t shaderMask =
          (shadow.pendingVs() ? 1u : 0u) | (shadow.pendingPs() ? 2u : 0u);
      const std::size_t shaderCount =
          (shaderMask != 0u) ? static_cast<std::size_t>(std::popcount(shaderMask)) : 0u;
      const bool vertexInput = shadow.pendingVdecl() || shadow.pendingFvf();
      const std::uint32_t vertexInputKind = shadow.pendingVdecl()
                                                ? D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION
                                                : D9C_COMMAND_CHUNK_VERTEX_INPUT_FVF;
      const std::size_t viCount = vertexInput ? 1u : 0u;
      const bool isIndexed = recordType == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE;
      const std::uint64_t ibWire =
          isIndexed ? d9cWireHandleValue(toWireHandle(bindings.indexBuffer.object)) : 0u;
      const bool ibBound = isIndexed && bindings.indexBuffer.object != nullptr;
      const bool emitIndex = isIndexed && (shadow.pendingIb() || !indexBufferKnown ||
                                           submittedIndexBufferWire != ibWire ||
                                           (!chunkRetainedIndexBuffer && ibBound));
      const std::size_t ibCount = emitIndex ? 1u : 0u;

      std::uint32_t rtMask = 0u;
      std::size_t rtCount = 0u;
      std::size_t dsCount = 0u;
      std::size_t vpCount = 0u;
      std::size_t scCount = 0u;
      std::size_t matCount = 0u;
      std::uint32_t cpMask = 0u;
      std::size_t cpCount = 0u;
      std::size_t tssCount = 0u;
      std::size_t smpCount = 0u;
      std::size_t tfCount = 0u;
      std::uint32_t ltMask = 0u;
      std::size_t ltCount = 0u;
      std::uint32_t leMask = 0u;
      std::size_t leCount = 0u;
      if (__builtin_expect(anyCold, 0)) {
        constexpr std::uint32_t kAllLights = (1u << D9C_DRAW_PACKET_MAX_LIGHTS) - 1u;
        rtMask = shadow.pendingRtMask() & kAllRts;
        rtCount = static_cast<std::size_t>(std::popcount(rtMask));
        dsCount = shadow.pendingDs() ? 1u : 0u;
        vpCount = shadow.pendingViewport() ? 1u : 0u;
        scCount = shadow.pendingScissor() ? 1u : 0u;
        matCount = shadow.pendingMaterial() ? 1u : 0u;
        cpMask = shadow.pendingClipPlaneMask() & 0x3fu;
        cpCount = static_cast<std::size_t>(std::popcount(cpMask));
        tssCount = shadow.pendingTssTyped().size();
        smpCount = shadow.pendingSamplerStatesTyped().size();
        tfCount = shadow.pendingTransformsTyped().size();
        ltMask = shadow.pendingLightSlotMask() & kAllLights;
        ltCount = static_cast<std::size_t>(std::popcount(ltMask));
        leMask = shadow.pendingLightEnableValidMask() & kAllLights;
        leCount = static_cast<std::size_t>(std::popcount(leMask));
      }
      const std::size_t upIdxBytes = isIndexedUp ? upPayloads.upIndex.size() : 0u;
      const std::size_t upVtxBytes = isUp ? upPayloads.upVertex.size() : 0u;

      const bool hasDeclHandle =
          vertexInput && vertexInputKind == D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION;
      const bool hasHandles = (texMask | streamMask | shaderMask | rtMask |
                               static_cast<std::uint32_t>(dsCount) |
                               static_cast<std::uint32_t>(ibCount) |
                               (hasDeclHandle ? 1u : 0u)) != 0u;

      if (hasHandles) {
        const auto usable = [](const PeWireObjectRef& ref, std::uint32_t kind) noexcept {
          return ref.object == nullptr || ref.valid(kind);
        };
        for (std::uint32_t m = texMask; m != 0u; m &= m - 1u) {
          const auto s = static_cast<std::uint32_t>(std::countr_zero(m));
          if (!usable(bindings.textures[s], D9C_CHUNK_HANDLE_KIND_TEXTURE)) {
            lastAdmissionFailure_ = AdmissionFailure::Malformed;
            return false;
          }
        }
        for (std::uint32_t m = streamMask; m != 0u; m &= m - 1u) {
          const auto s = static_cast<std::uint32_t>(std::countr_zero(m));
          if (!usable(bindings.streams[s].buffer, D9C_CHUNK_HANDLE_KIND_BUFFER)) {
            lastAdmissionFailure_ = AdmissionFailure::Malformed;
            return false;
          }
        }
        if (((shaderMask & 1u) != 0u && !usable(bindings.vs, D9C_CHUNK_HANDLE_KIND_SHADER)) ||
            ((shaderMask & 2u) != 0u && !usable(bindings.ps, D9C_CHUNK_HANDLE_KIND_SHADER)) ||
            (hasDeclHandle && !usable(bindings.vdecl, D9C_CHUNK_HANDLE_KIND_VERTEX_DECL)) ||
            (emitIndex && !usable(bindings.indexBuffer, D9C_CHUNK_HANDLE_KIND_BUFFER)) ||
            (dsCount != 0u && !usable(bindings.depthStencil, D9C_CHUNK_HANDLE_KIND_SURFACE))) {
          lastAdmissionFailure_ = AdmissionFailure::Malformed;
          return false;
        }
        for (std::uint32_t m = rtMask; m != 0u; m &= m - 1u) {
          const auto s = static_cast<std::uint32_t>(std::countr_zero(m));
          if (!usable(bindings.renderTargets[s], D9C_CHUNK_HANDLE_KIND_SURFACE)) {
            lastAdmissionFailure_ = AdmissionFailure::Malformed;
            return false;
          }
        }
      }

      if (rsCount > D9C_DRAW_PACKET_MAX_RENDER_STATES ||
          (__builtin_expect(anyCold, 0) &&
           (tssCount > D9C_DRAW_PACKET_MAX_TSS || smpCount > D9C_DRAW_PACKET_MAX_SAMPLER ||
            tfCount > D9C_DRAW_PACKET_MAX_TRANSFORMS))) {
        lastAdmissionFailure_ = AdmissionFailure::Malformed;
        return false;
      }
      if (rsCount > MaxSparseValues - sparseCounts_.values[kRenderStates] ||
          (hasHandles &&
           (texCount > MaxSparseValues - sparseCounts_.values[kTextures] ||
            streamCount > MaxSparseValues - sparseCounts_.values[kStreams] ||
            shaderCount > MaxSparseValues - sparseCounts_.values[kShaders] ||
            ibCount > MaxSparseValues - sparseCounts_.values[kIndexBuffers])) ||
          viCount > MaxSparseValues - sparseCounts_.values[kVertexInputs] ||
          (__builtin_expect(anyCold, 0) &&
           (rtCount > MaxSparseValues - sparseCounts_.values[kRenderTargets] ||
            dsCount > MaxSparseValues - sparseCounts_.values[kDepthStencils] ||
            vpCount > MaxSparseValues - sparseCounts_.values[kViewports] ||
            scCount > MaxSparseValues - sparseCounts_.values[kScissors] ||
            matCount > MaxSparseValues - sparseCounts_.values[kMaterials] ||
            cpCount > MaxSparseValues - sparseCounts_.values[kClipPlanes] ||
            tssCount > MaxSparseValues - sparseCounts_.values[kTextureStageStates] ||
            smpCount > MaxSparseValues - sparseCounts_.values[kSamplerStates] ||
            tfCount > MaxSparseValues - sparseCounts_.values[kTransforms] ||
            ltCount > MaxSparseValues - sparseCounts_.values[kLights] ||
            leCount > MaxSparseValues - sparseCounts_.values[kLightEnables]))) {
        lastAdmissionFailure_ = AdmissionFailure::Capacity;
        return false;
      }

      DirectDrawConstRangeDesc constDescs[D9C_DRAW_PACKET_CONST_DELTA_COUNT] = {
          {D9C_COMMAND_CHUNK_SECTION_VS_CONST_F, 16u, &constants.vsConstF, 0u, 0u, 0u, false},
          {D9C_COMMAND_CHUNK_SECTION_VS_CONST_I, 16u, &constants.vsConstI, 0u, 0u, 0u, false},
          {D9C_COMMAND_CHUNK_SECTION_VS_CONST_B, 4u, &constants.vsConstB, 0u, 0u, 0u, false},
          {D9C_COMMAND_CHUNK_SECTION_PS_CONST_F, 16u, &constants.psConstF, 0u, 0u, 0u, false},
          {D9C_COMMAND_CHUNK_SECTION_PS_CONST_I, 16u, &constants.psConstI, 0u, 0u, 0u, false},
          {D9C_COMMAND_CHUNK_SECTION_PS_CONST_B, 4u, &constants.psConstB, 0u, 0u, 0u, false},
      };
      std::size_t constSemanticBytes = 0u;
      const std::size_t umaBankBytes =
          umaConstBanks.size() * sizeof(D9CCommandChunkWireUmaConstBank);
      std::uint32_t sectionCount =
          (rsCount != 0u) + (texCount != 0u) + (streamCount != 0u) + (shaderCount != 0u) +
          (viCount != 0u) + (ibCount != 0u) + (rtCount != 0u) + (dsCount != 0u) + (vpCount != 0u) +
          (scCount != 0u) + (matCount != 0u) + (cpCount != 0u) + (tssCount != 0u) +
          (smpCount != 0u) + (tfCount != 0u) + (ltCount != 0u) + (leCount != 0u) +
          (upIdxBytes != 0u) + (upVtxBytes != 0u) + (umaBankBytes != 0u);
      if (inlineConstDelta) {
        const std::uint32_t constLimits[D9C_DRAW_PACKET_CONST_DELTA_COUNT] = {
            vsFloatConstLimit, 16u, 16u, psFloatConstLimit, 16u, 16u,
        };
        std::uint8_t activeMask =
            precomputedConsts != nullptr ? precomputedConsts->activeMask : 0x3fu;
        while (activeMask != 0u) {
          const std::uint32_t k = static_cast<std::uint32_t>(std::countr_zero(activeMask));
          activeMask &= static_cast<std::uint8_t>(activeMask - 1u);
          auto& desc = constDescs[k];
          std::uint32_t start = 0u;
          std::uint32_t end = 0u;
          if (precomputedConsts != nullptr) {
            const auto& r = precomputedConsts->ranges[k];
            if (!r.active) continue;
            start = r.start;
            end = r.end;
          } else {
            if (!desc.shadow->dirtyRangeBelow(constLimits[k], start, end)) continue;
          }
          const std::uint32_t count = end - start;
          if (!d9c_draw_packet_const_delta_section_range_valid(k, start, count)) {
            lastAdmissionFailure_ = AdmissionFailure::Malformed;
            return false;
          }
          const std::size_t offset = static_cast<std::size_t>(start) * desc.elemSize;
          const std::size_t regBytes = static_cast<std::size_t>(count) * desc.elemSize;
          if (regBytes > desc.shadow->values.size() ||
              offset > desc.shadow->values.size() - regBytes) {
            lastAdmissionFailure_ = AdmissionFailure::Malformed;
            return false;
          }
          desc.startRegister = start;
          desc.registerCount = count;
          desc.regBytes = regBytes;
          desc.active = true;
          if (regBytes > MaxSemanticBytes - constSemanticBytes) {
            lastAdmissionFailure_ = AdmissionFailure::Capacity;
            return false;
          }
          constSemanticBytes += regBytes;
          ++sectionCount;
        }
      }
      if (constSemanticBytes > MaxSemanticBytes - semanticBytes_) {
        lastAdmissionFailure_ = AdmissionFailure::Capacity;
        return false;
      }

      const std::size_t upPadBetween = (upIdxBytes != 0u && upVtxBytes != 0u)
                                           ? ((upIdxBytes + 3u) & ~std::size_t{3u}) - upIdxBytes
                                           : 0u;
      const std::size_t upLastBytes = upVtxBytes != 0u ? upVtxBytes : upIdxBytes;
      const std::size_t umaPadBefore =
          (umaBankBytes != 0u && upLastBytes != 0u)
              ? (((upLastBytes + 3u) & ~std::size_t{3u}) - upLastBytes)
              : 0u;
      std::size_t upSemanticBytes = 0u;
      if (upIdxBytes > MaxSemanticBytes - constSemanticBytes - semanticBytes_ ||
          upVtxBytes > MaxSemanticBytes - constSemanticBytes - semanticBytes_ - upIdxBytes) {
        lastAdmissionFailure_ = AdmissionFailure::Capacity;
        return false;
      }
      upSemanticBytes = upIdxBytes + upVtxBytes;

      std::size_t sectionDataBytes = 0u;
      if (rsCount != 0u) sectionDataBytes += rsCount * sizeof(D9CCommandChunkWireRenderState);
      if (hasHandles) {
        sectionDataBytes += texCount * sizeof(D9CCommandChunkWireTextureBinding);
        sectionDataBytes += streamCount * sizeof(D9CCommandChunkWireStreamBinding);
        sectionDataBytes += shaderCount * sizeof(D9CCommandChunkWireShaderBinding);
        sectionDataBytes += ibCount * sizeof(D9CCommandChunkWireIndexBinding);
      }
      if (viCount != 0u) sectionDataBytes += sizeof(D9CCommandChunkWireVertexInput);
      if (__builtin_expect(anyCold, 0)) {
        sectionDataBytes += rtCount * sizeof(D9CCommandChunkWireRenderTargetBinding);
        sectionDataBytes += dsCount * sizeof(D9CCommandChunkWireDepthStencilBinding);
        sectionDataBytes += vpCount * sizeof(D9CViewport);
        sectionDataBytes += scCount * sizeof(D9CRect);
        sectionDataBytes += matCount * sizeof(D9CMaterial);
        sectionDataBytes += cpCount * sizeof(D9CCommandChunkWireClipPlane);
        sectionDataBytes += tssCount * sizeof(D9CDrawPacketTextureStageState);
        sectionDataBytes += smpCount * sizeof(D9CDrawPacketSamplerState);
        sectionDataBytes += tfCount * sizeof(D9CDrawPacketTransform);
        sectionDataBytes += ltCount * sizeof(D9CCommandChunkWireLight);
        sectionDataBytes += leCount * sizeof(D9CCommandChunkWireLightEnable);
      }
      for (const auto& desc : constDescs) {
        if (desc.active) {
          sectionDataBytes += sizeof(D9CCommandChunkWireConstantRange) + desc.regBytes;
        }
      }
      sectionDataBytes += upIdxBytes + upPadBetween + upVtxBytes + umaPadBefore + umaBankBytes;

      const std::size_t sectionTableOffset = sizeof(D9CCommandChunkWireDrawHeader);
      const std::size_t sectionPayloadOffset =
          sectionTableOffset +
          static_cast<std::size_t>(sectionCount) * sizeof(D9CCommandChunkWireSectionDesc);
      const std::size_t recordPayloadBytes = sectionPayloadOffset + sectionDataBytes;

      std::size_t aligned = 0u;
      if (emissionHandleCount_ > Storage::maxWireHandles ||
          !alignEmission(emissionPayloadBytes_, rule->payloadAlignment, aligned) ||
          aligned > Storage::maxWirePayloadBytes ||
          recordPayloadBytes > Storage::maxWirePayloadBytes - aligned ||
          aligned > std::numeric_limits<std::uint32_t>::max() ||
          recordPayloadBytes > std::numeric_limits<std::uint32_t>::max()) {
        lastAdmissionFailure_ = AdmissionFailure::Capacity;
        return false;
      }
      const std::size_t nextPayload = aligned + recordPayloadBytes;
      if (nextPayload > std::numeric_limits<std::uint32_t>::max() ||
          !fitsStagedWire(emissionHandleCount_, nextPayload)) {
        lastAdmissionFailure_ = AdmissionFailure::Capacity;
        return false;
      }
      if (!ensureDirectSlotFitsBeforeWrite(recordCount_ + 1u, emissionHandleCount_, nextPayload)) {
        lastAdmissionFailure_ = AdmissionFailure::Capacity;
        return false;
      }

      // Fast no-handle path: when no handle-bearing sections are dirty (the common
      // constants + render-state draw in CoP), validate layout up front and write
      // directly into the ring slot without taking a StateCheckpoint or reserving
      // local handle arrays.
      if (!hasHandles && !anyCold) {
        const auto layout =
            planExactCommandChunkLayout(static_cast<std::uint32_t>(recordCount_ + 1u),
                                        static_cast<std::uint32_t>(emissionHandleCount_),
                                        static_cast<std::uint32_t>(nextPayload));
        if (!layout.valid() || layout.totalBytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES) {
          lastAdmissionFailure_ = AdmissionFailure::Capacity;
          return false;
        }
        std::byte* const arenaBase = payloadArenaPtr();
        if (aligned > emissionPayloadBytes_) {
          std::fill_n(arenaBase + emissionPayloadBytes_, aligned - emissionPayloadBytes_,
                      std::byte{0});
        }
        std::byte* const recBase = arenaBase + aligned;
        D9CCommandChunkWireDrawHeader wireHeader = drawHeader;
        wireHeader.flags = 0u;
        wireHeader.sectionCount = sectionCount;
        wireHeader.sectionTableOffset = static_cast<std::uint32_t>(sectionTableOffset);
        wireHeader.sectionPayloadOffset = static_cast<std::uint32_t>(sectionPayloadOffset);
        wireHeader.reserved0 = 0u;
        std::memcpy(recBase, &wireHeader, sizeof(wireHeader));

        auto* const tablePtr =
            reinterpret_cast<D9CCommandChunkWireSectionDesc*>(recBase + sectionTableOffset);
        std::uint32_t secIdx = 0u;
        std::uint32_t dataCursor = static_cast<std::uint32_t>(sectionPayloadOffset);
        if (rsCount != 0u) {
          const std::uint32_t byteSize =
              static_cast<std::uint32_t>(rsCount * sizeof(D9CCommandChunkWireRenderState));
          tablePtr[secIdx++] = {
              .kind = D9C_COMMAND_CHUNK_SECTION_RENDER_STATE,
              .elementSize = static_cast<std::uint16_t>(sizeof(D9CCommandChunkWireRenderState)),
              .count = static_cast<std::uint32_t>(rsCount),
              .payloadOffset = dataCursor,
              .byteSize = byteSize,
          };
          std::size_t outCursor = dataCursor;
          renderStates.forEach([&](RenderStateSlot state, std::uint32_t value) noexcept {
            const D9CCommandChunkWireRenderState row{.state = rawSlot(state), .value = value};
            std::memcpy(recBase + outCursor, &row, sizeof(row));
            outCursor += sizeof(row);
          });
          dataCursor += byteSize;
        }
        if (viCount != 0u) {
          constexpr std::uint32_t byteSize =
              static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireVertexInput));
          tablePtr[secIdx++] = {
              .kind = D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT,
              .elementSize = static_cast<std::uint16_t>(sizeof(D9CCommandChunkWireVertexInput)),
              .count = 1u,
              .payloadOffset = dataCursor,
              .byteSize = byteSize,
          };
          const D9CCommandChunkWireVertexInput row{
              .valid = 1u,
              .kind = vertexInputKind,
              .value = bindings.fvf,
              .handleIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX,
          };
          std::memcpy(recBase + dataCursor, &row, sizeof(row));
          dataCursor += byteSize;
        }
        for (const auto& desc : constDescs) {
          if (!desc.active) continue;
          const std::uint32_t byteSize =
              static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireConstantRange) + desc.regBytes);
          tablePtr[secIdx++] = {
              .kind = desc.sectionKind,
              .elementSize = desc.elemSize,
              .count = desc.registerCount,
              .payloadOffset = dataCursor,
              .byteSize = byteSize,
          };
          const D9CCommandChunkWireConstantRange hdr{
              .startRegister = desc.startRegister,
              .registerCount = desc.registerCount,
          };
          std::memcpy(recBase + dataCursor, &hdr, sizeof(hdr));
          std::memcpy(recBase + dataCursor + sizeof(hdr),
                      desc.shadow->values.data() +
                          static_cast<std::size_t>(desc.startRegister) * desc.elemSize,
                      desc.regBytes);
          dataCursor += byteSize;
        }
        if (upIdxBytes != 0u) {
          tablePtr[secIdx++] = {
              .kind = D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA,
              .elementSize = static_cast<std::uint16_t>(sizeof(std::byte)),
              .count = static_cast<std::uint32_t>(upIdxBytes),
              .payloadOffset = dataCursor,
              .byteSize = static_cast<std::uint32_t>(upIdxBytes),
          };
          std::memcpy(recBase + dataCursor, upPayloads.upIndex.data(), upIdxBytes);
          dataCursor += static_cast<std::uint32_t>(upIdxBytes);
        }
        if (upVtxBytes != 0u) {
          if (upPadBetween != 0u) {
            std::fill_n(recBase + dataCursor, upPadBetween, std::byte{0});
            dataCursor += static_cast<std::uint32_t>(upPadBetween);
          }
          tablePtr[secIdx++] = {
              .kind = D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA,
              .elementSize = static_cast<std::uint16_t>(sizeof(std::byte)),
              .count = static_cast<std::uint32_t>(upVtxBytes),
              .payloadOffset = dataCursor,
              .byteSize = static_cast<std::uint32_t>(upVtxBytes),
          };
          std::memcpy(recBase + dataCursor, upPayloads.upVertex.data(), upVtxBytes);
          dataCursor += static_cast<std::uint32_t>(upVtxBytes);
        }
        if (umaBankBytes != 0u) {
          if (umaPadBefore != 0u) {
            std::fill_n(recBase + dataCursor, umaPadBefore, std::byte{0});
            dataCursor += static_cast<std::uint32_t>(umaPadBefore);
          }
          tablePtr[secIdx++] = {
              .kind = D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK,
              .elementSize = static_cast<std::uint16_t>(sizeof(D9CCommandChunkWireUmaConstBank)),
              .count = static_cast<std::uint32_t>(umaConstBanks.size()),
              .payloadOffset = dataCursor,
              .byteSize = static_cast<std::uint32_t>(umaBankBytes),
          };
          std::memcpy(recBase + dataCursor, umaConstBanks.data(), umaBankBytes);
          dataCursor += static_cast<std::uint32_t>(umaBankBytes);
        }
        storage_->wireRecords[recordCount_] = {
            .type = recordType,
            .flags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
            .payloadOffset = static_cast<std::uint32_t>(aligned),
            .payloadSize = static_cast<std::uint32_t>(recordPayloadBytes),
            .firstHandle = static_cast<std::uint32_t>(emissionHandleCount_),
            .handleCount = 0u,
            .reserved0 = 0u,
            .reserved1 = 0u,
        };
        storage_->records[recordCount_] = {
            .producer = producer,
            .recordType = recordType,
            .recordFlags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
            .sourceOrdinal = sourceOrdinal,
            .recordOrdinal = recordOrdinal,
        };
        ++recordCount_;
        emissionPayloadBytes_ = nextPayload;
        semanticBytes_ += constSemanticBytes + upSemanticBytes;
        sparseCounts_.values[kRenderStates] += rsCount;
        sparseCounts_.values[kVertexInputs] += viCount;
        lastSourceOrdinal_ = sourceOrdinal;
        lastRecordOrdinal_ = recordOrdinal;

        auto consumer = shadow.consume();
        if (rsCount != 0u) consumer.acceptAllRenderStates();
        if (vertexInput) consumer.acceptFvf();
        for (auto& desc : constDescs) {
          if (desc.active) {
            desc.shadow->clearDirtyRange(desc.startRegister,
                                         desc.startRegister + desc.registerCount);
          }
        }
        clearUmaConstDirtyBatch(constants, umaConstBanks);
        outReceipt.emittedStreamMask = 0u;
        outReceipt.hasIndexedReceipt = false;
        outReceipt.indexedReceiptWire = 0u;
        outReceipt.indexedReceiptBound = false;
        return true;
      }

      const DirectDrawSlowParams slowParams{
          .producer = producer,
          .recordType = recordType,
          .drawHeader = &drawHeader,
          .shadow = &shadow,
          .constants = &constants,
          .bindings = &bindings,
          .upPayloads = &upPayloads,
          .umaConstBanks = umaConstBanks,
          .constDescs = constDescs,
          .sourceOrdinal = sourceOrdinal,
          .recordOrdinal = recordOrdinal,
          .ibWire = ibWire,
          .aligned = aligned,
          .sectionTableOffset = sectionTableOffset,
          .sectionPayloadOffset = sectionPayloadOffset,
          .recordPayloadBytes = recordPayloadBytes,
          .nextPayload = nextPayload,
          .constSemanticBytes = constSemanticBytes,
          .upSemanticBytes = upSemanticBytes,
          .upIdxBytes = upIdxBytes,
          .upVtxBytes = upVtxBytes,
          .upPadBetween = upPadBetween,
          .umaPadBefore = umaPadBefore,
          .umaBankBytes = umaBankBytes,
          .rsCount = rsCount,
          .texCount = texCount,
          .streamCount = streamCount,
          .shaderCount = shaderCount,
          .viCount = viCount,
          .ibCount = ibCount,
          .rtCount = rtCount,
          .dsCount = dsCount,
          .vpCount = vpCount,
          .scCount = scCount,
          .matCount = matCount,
          .cpCount = cpCount,
          .tssCount = tssCount,
          .smpCount = smpCount,
          .tfCount = tfCount,
          .ltCount = ltCount,
          .leCount = leCount,
          .sectionCount = sectionCount,
          .texMask = texMask,
          .streamMask = streamMask,
          .shaderMask = shaderMask,
          .vertexInputKind = vertexInputKind,
          .rtMask = rtMask,
          .cpMask = cpMask,
          .ltMask = ltMask,
          .leMask = leMask,
          .vertexInput = vertexInput,
          .emitIndex = emitIndex,
          .ibBound = ibBound,
          .hasHandles = hasHandles,
          .anyCold = anyCold,
      };
      return tryAppendDirectSparseDrawRecordSlow(slowParams, outReceipt);
  }

  // Outlined slow path for handle-bearing or cold-state draws so the hot
  // no-handle path avoids allocating the 1,840 B `localHandles`/`StateCheckpoint`
  // stack frame on every draw.
  [[gnu::noinline]] bool tryAppendDirectSparseDrawRecordSlow(
      const DirectDrawSlowParams& p, PeDirectSparseDrawReceipt& outReceipt) noexcept {
      PeHotStateShadow& shadow = *p.shadow;
      PeConstShadowBlock& constants = *p.constants;
      const PeBindingView& bindings = *p.bindings;
      const PeDrawPayloads& upPayloads = *p.upPayloads;
      const auto renderStates = shadow.pendingRenderStatesTyped();
      const auto tss = shadow.pendingTssTyped();
      const auto samplers = shadow.pendingSamplerStatesTyped();
      const auto transforms = shadow.pendingTransformsTyped();
      const auto producer = p.producer;
      const auto recordType = p.recordType;
      const auto& drawHeader = *p.drawHeader;
      const auto umaConstBanks = p.umaConstBanks;
      const auto* const constDescs = p.constDescs;
      const auto sourceOrdinal = p.sourceOrdinal;
      const auto recordOrdinal = p.recordOrdinal;
      const auto ibWire = p.ibWire;
      const auto aligned = p.aligned;
      const auto sectionTableOffset = p.sectionTableOffset;
      const auto sectionPayloadOffset = p.sectionPayloadOffset;
      const auto recordPayloadBytes = p.recordPayloadBytes;
      const auto nextPayload = p.nextPayload;
      const auto constSemanticBytes = p.constSemanticBytes;
      const auto upSemanticBytes = p.upSemanticBytes;
      const auto upIdxBytes = p.upIdxBytes;
      const auto upVtxBytes = p.upVtxBytes;
      const auto upPadBetween = p.upPadBetween;
      const auto umaPadBefore = p.umaPadBefore;
      const auto umaBankBytes = p.umaBankBytes;
      const auto rsCount = p.rsCount;
      const auto texCount = p.texCount;
      const auto streamCount = p.streamCount;
      const auto shaderCount = p.shaderCount;
      const auto viCount = p.viCount;
      const auto ibCount = p.ibCount;
      const auto rtCount = p.rtCount;
      const auto dsCount = p.dsCount;
      const auto vpCount = p.vpCount;
      const auto scCount = p.scCount;
      const auto matCount = p.matCount;
      const auto cpCount = p.cpCount;
      const auto tssCount = p.tssCount;
      const auto smpCount = p.smpCount;
      const auto tfCount = p.tfCount;
      const auto ltCount = p.ltCount;
      const auto leCount = p.leCount;
      const auto sectionCount = p.sectionCount;
      const auto texMask = p.texMask;
      const auto streamMask = p.streamMask;
      const auto shaderMask = p.shaderMask;
      const auto vertexInputKind = p.vertexInputKind;
      const auto rtMask = p.rtMask;
      const auto cpMask = p.cpMask;
      const auto ltMask = p.ltMask;
      const auto leMask = p.leMask;
      const auto vertexInput = p.vertexInput;
      const auto emitIndex = p.emitIndex;
      const auto ibBound = p.ibBound;
      const auto anyCold = p.anyCold;

      const auto checkpoint = checkpointState();
      retainedCheckpoint_ = checkpoint.retained;
      DirectWireHandleScratch handleScratch;
      const bool dedupChunkHandles = (directSlotBase_ != nullptr);
      const auto& localHandles = handleScratch.localHandles;
      const auto& localHandleCount = handleScratch.localHandleCount;

      const auto abortMaterialization = [&](AdmissionFailure failure) noexcept {
        lastAdmissionFailure_ =
            handleScratch.capacityRejected ? AdmissionFailure::Capacity : failure;
        for (std::uint32_t k = 0u; k < handleScratch.assignedPinWireCount; ++k) {
          *handleScratch.assignedPinWireIndices[k] = kPeSemanticNoSlot;
        }
        std::fill_n(payloadArenaPtr() + emissionPayloadBytes_,
                    (aligned - emissionPayloadBytes_) + recordPayloadBytes, std::byte{0});
        rollback(checkpoint);
        return false;
      };

      std::byte* const arenaBase = payloadArenaPtr();
      if (aligned > emissionPayloadBytes_) {
        std::fill_n(arenaBase + emissionPayloadBytes_, aligned - emissionPayloadBytes_,
                    std::byte{0});
      }
      std::byte* const recBase = arenaBase + aligned;
      D9CCommandChunkWireDrawHeader wireHeader = drawHeader;
      wireHeader.flags = 0u;
      wireHeader.sectionCount = sectionCount;
      wireHeader.sectionTableOffset = static_cast<std::uint32_t>(sectionTableOffset);
      wireHeader.sectionPayloadOffset = static_cast<std::uint32_t>(sectionPayloadOffset);
      wireHeader.reserved0 = 0u;
      std::memcpy(recBase, &wireHeader, sizeof(wireHeader));

      auto* const tablePtr =
          reinterpret_cast<D9CCommandChunkWireSectionDesc*>(recBase + sectionTableOffset);
      std::uint32_t secIdx = 0u;
      std::uint32_t dataCursor = static_cast<std::uint32_t>(sectionPayloadOffset);

      if (rsCount != 0u) {
        const std::uint32_t byteSize =
            static_cast<std::uint32_t>(rsCount * sizeof(D9CCommandChunkWireRenderState));
        tablePtr[secIdx++] = {
            .kind = D9C_COMMAND_CHUNK_SECTION_RENDER_STATE,
            .elementSize = static_cast<std::uint16_t>(sizeof(D9CCommandChunkWireRenderState)),
            .count = static_cast<std::uint32_t>(rsCount),
            .payloadOffset = dataCursor,
            .byteSize = byteSize,
        };
        std::size_t outCursor = dataCursor;
        renderStates.forEach([&](RenderStateSlot state, std::uint32_t value) noexcept {
          const D9CCommandChunkWireRenderState row{.state = rawSlot(state), .value = value};
          std::memcpy(recBase + outCursor, &row, sizeof(row));
          outCursor += sizeof(row);
        });
        dataCursor += byteSize;
      }
      if (texCount != 0u) {
        const std::uint32_t byteSize =
            static_cast<std::uint32_t>(texCount * sizeof(D9CCommandChunkWireTextureBinding));
        tablePtr[secIdx++] = {
            .kind = D9C_COMMAND_CHUNK_SECTION_TEXTURE,
            .elementSize = static_cast<std::uint16_t>(sizeof(D9CCommandChunkWireTextureBinding)),
            .count = static_cast<std::uint32_t>(texCount),
            .payloadOffset = dataCursor,
            .byteSize = byteSize,
        };
        std::size_t outCursor = dataCursor;
        for (std::uint32_t m = texMask; m != 0u; m &= m - 1u) {
          const auto slot = static_cast<std::uint32_t>(std::countr_zero(m));
          D9CCommandChunkWireTextureBinding row{};
          row.slot = slot;
          row.valid = 1u;
          if (!acquireWireHandleUnified(bindings.textures[slot], handleScratch, dedupChunkHandles,
                                        row.handleIndex)) {
            return abortMaterialization(AdmissionFailure::SparseTextures);
          }
          std::memcpy(recBase + outCursor, &row, sizeof(row));
          outCursor += sizeof(row);
        }
        dataCursor += byteSize;
      }
      if (streamCount != 0u) {
        const std::uint32_t byteSize =
            static_cast<std::uint32_t>(streamCount * sizeof(D9CCommandChunkWireStreamBinding));
        tablePtr[secIdx++] = {
            .kind = D9C_COMMAND_CHUNK_SECTION_STREAM,
            .elementSize = static_cast<std::uint16_t>(sizeof(D9CCommandChunkWireStreamBinding)),
            .count = static_cast<std::uint32_t>(streamCount),
            .payloadOffset = dataCursor,
            .byteSize = byteSize,
        };
        std::size_t outCursor = dataCursor;
        for (std::uint32_t m = streamMask; m != 0u; m &= m - 1u) {
          const auto slot = static_cast<std::uint32_t>(std::countr_zero(m));
          D9CCommandChunkWireStreamBinding row{};
          row.slot = slot;
          row.valid = 1u;
          row.offset = bindings.streams[slot].offset;
          row.stride = bindings.streams[slot].stride;
          row.frequency = bindings.streamFrequencies[slot];
          if (!acquireWireHandleUnified(bindings.streams[slot].buffer, handleScratch,
                                        dedupChunkHandles, row.handleIndex)) {
            return abortMaterialization(AdmissionFailure::SparseStreams);
          }
          std::memcpy(recBase + outCursor, &row, sizeof(row));
          outCursor += sizeof(row);
        }
        dataCursor += byteSize;
      }
      if (shaderCount != 0u) {
        const std::uint32_t byteSize =
            static_cast<std::uint32_t>(shaderCount * sizeof(D9CCommandChunkWireShaderBinding));
        tablePtr[secIdx++] = {
            .kind = D9C_COMMAND_CHUNK_SECTION_SHADER,
            .elementSize = static_cast<std::uint16_t>(sizeof(D9CCommandChunkWireShaderBinding)),
            .count = static_cast<std::uint32_t>(shaderCount),
            .payloadOffset = dataCursor,
            .byteSize = byteSize,
        };
        std::size_t outCursor = dataCursor;
        for (std::uint32_t stage = 0u; stage < 2u; ++stage) {
          if ((shaderMask & (1u << stage)) == 0u) continue;
          D9CCommandChunkWireShaderBinding row{};
          row.stage = stage;
          row.valid = 1u;
          const auto& ref = stage == 0u ? bindings.vs : bindings.ps;
          if (!acquireWireHandleUnified(ref, handleScratch, dedupChunkHandles, row.handleIndex)) {
            return abortMaterialization(AdmissionFailure::SparseShaders);
          }
          std::memcpy(recBase + outCursor, &row, sizeof(row));
          outCursor += sizeof(row);
        }
        dataCursor += byteSize;
      }
      if (viCount != 0u) {
        constexpr std::uint32_t byteSize =
            static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireVertexInput));
        tablePtr[secIdx++] = {
            .kind = D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT,
            .elementSize = static_cast<std::uint16_t>(sizeof(D9CCommandChunkWireVertexInput)),
            .count = 1u,
            .payloadOffset = dataCursor,
            .byteSize = byteSize,
        };
        D9CCommandChunkWireVertexInput row{};
        row.valid = 1u;
        row.kind = vertexInputKind;
        row.value = bindings.fvf;
        if (vertexInputKind == D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION) {
          if (!acquireWireHandleUnified(bindings.vdecl, handleScratch, dedupChunkHandles,
                                        row.handleIndex)) {
            return abortMaterialization(AdmissionFailure::SparseVertexInputs);
          }
        } else {
          row.handleIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
        }
        std::memcpy(recBase + dataCursor, &row, sizeof(row));
        dataCursor += byteSize;
      }
      if (ibCount != 0u) {
        constexpr std::uint32_t byteSize =
            static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireIndexBinding));
        tablePtr[secIdx++] = {
            .kind = D9C_COMMAND_CHUNK_SECTION_INDEX_BUFFER,
            .elementSize = static_cast<std::uint16_t>(sizeof(D9CCommandChunkWireIndexBinding)),
            .count = 1u,
            .payloadOffset = dataCursor,
            .byteSize = byteSize,
        };
        D9CCommandChunkWireIndexBinding row{};
        row.valid = 1u;
        if (!acquireWireHandleUnified(bindings.indexBuffer, handleScratch, dedupChunkHandles,
                                      row.handleIndex)) {
          return abortMaterialization(AdmissionFailure::SparseIndexBuffers);
        }
        std::memcpy(recBase + dataCursor, &row, sizeof(row));
        dataCursor += byteSize;
      }
      if (__builtin_expect(anyCold, 0)) {
        if (rtCount != 0u) {
          const std::uint32_t byteSize =
              static_cast<std::uint32_t>(rtCount * sizeof(D9CCommandChunkWireRenderTargetBinding));
          tablePtr[secIdx++] = {
              .kind = D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET,
              .elementSize =
                  static_cast<std::uint16_t>(sizeof(D9CCommandChunkWireRenderTargetBinding)),
              .count = static_cast<std::uint32_t>(rtCount),
              .payloadOffset = dataCursor,
              .byteSize = byteSize,
          };
          std::size_t outCursor = dataCursor;
          for (std::uint32_t m = rtMask; m != 0u; m &= m - 1u) {
            const auto slot = static_cast<std::uint32_t>(std::countr_zero(m));
            D9CCommandChunkWireRenderTargetBinding row{};
            row.slot = slot;
            row.valid = 1u;
            if (!acquireWireHandleUnified(bindings.renderTargets[slot], handleScratch,
                                          dedupChunkHandles, row.handleIndex)) {
              return abortMaterialization(AdmissionFailure::SparseRenderTargets);
            }
            std::memcpy(recBase + outCursor, &row, sizeof(row));
            outCursor += sizeof(row);
          }
          dataCursor += byteSize;
        }
        if (dsCount != 0u) {
          constexpr std::uint32_t byteSize =
              static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireDepthStencilBinding));
          tablePtr[secIdx++] = {
              .kind = D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL,
              .elementSize =
                  static_cast<std::uint16_t>(sizeof(D9CCommandChunkWireDepthStencilBinding)),
              .count = 1u,
              .payloadOffset = dataCursor,
              .byteSize = byteSize,
          };
          D9CCommandChunkWireDepthStencilBinding row{};
          row.valid = 1u;
          if (!acquireWireHandleUnified(bindings.depthStencil, handleScratch, dedupChunkHandles,
                                        row.handleIndex)) {
            return abortMaterialization(AdmissionFailure::SparseDepthStencils);
          }
          std::memcpy(recBase + dataCursor, &row, sizeof(row));
          dataCursor += byteSize;
        }
        if (vpCount != 0u) {
          constexpr std::uint32_t byteSize = static_cast<std::uint32_t>(sizeof(D9CViewport));
          tablePtr[secIdx++] = {
              .kind = D9C_COMMAND_CHUNK_SECTION_VIEWPORT,
              .elementSize = static_cast<std::uint16_t>(sizeof(D9CViewport)),
              .count = 1u,
              .payloadOffset = dataCursor,
              .byteSize = byteSize,
          };
          const auto& vp = shadow.viewportShadow();
          std::memcpy(recBase + dataCursor, &vp, sizeof(vp));
          dataCursor += byteSize;
        }
        if (scCount != 0u) {
          constexpr std::uint32_t byteSize = static_cast<std::uint32_t>(sizeof(D9CRect));
          tablePtr[secIdx++] = {
              .kind = D9C_COMMAND_CHUNK_SECTION_SCISSOR,
              .elementSize = static_cast<std::uint16_t>(sizeof(D9CRect)),
              .count = 1u,
              .payloadOffset = dataCursor,
              .byteSize = byteSize,
          };
          const auto& sc = shadow.scissorShadow();
          std::memcpy(recBase + dataCursor, &sc, sizeof(sc));
          dataCursor += byteSize;
        }
        if (matCount != 0u) {
          constexpr std::uint32_t byteSize = static_cast<std::uint32_t>(sizeof(D9CMaterial));
          tablePtr[secIdx++] = {
              .kind = D9C_COMMAND_CHUNK_SECTION_MATERIAL,
              .elementSize = static_cast<std::uint16_t>(sizeof(D9CMaterial)),
              .count = 1u,
              .payloadOffset = dataCursor,
              .byteSize = byteSize,
          };
          const auto& mat = shadow.materialShadow();
          std::memcpy(recBase + dataCursor, &mat, sizeof(mat));
          dataCursor += byteSize;
        }
        if (cpCount != 0u) {
          const std::uint32_t byteSize =
              static_cast<std::uint32_t>(cpCount * sizeof(D9CCommandChunkWireClipPlane));
          tablePtr[secIdx++] = {
              .kind = D9C_COMMAND_CHUNK_SECTION_CLIP_PLANE,
              .elementSize = static_cast<std::uint16_t>(sizeof(D9CCommandChunkWireClipPlane)),
              .count = static_cast<std::uint32_t>(cpCount),
              .payloadOffset = dataCursor,
              .byteSize = byteSize,
          };
          std::size_t outCursor = dataCursor;
          for (std::uint32_t slot = 0u; slot < 6u; ++slot) {
            if ((cpMask & (1u << slot)) == 0u) continue;
            D9CCommandChunkWireClipPlane row{};
            row.slot = slot;
            std::memcpy(row.values, &shadow.clipPlaneShadow()[slot * 4u], sizeof(row.values));
            std::memcpy(recBase + outCursor, &row, sizeof(row));
            outCursor += sizeof(row);
          }
          dataCursor += byteSize;
        }
        if (tssCount != 0u) {
          const std::uint32_t byteSize =
              static_cast<std::uint32_t>(tssCount * sizeof(D9CDrawPacketTextureStageState));
          tablePtr[secIdx++] = {
              .kind = D9C_COMMAND_CHUNK_SECTION_TEXTURE_STAGE_STATE,
              .elementSize = static_cast<std::uint16_t>(sizeof(D9CDrawPacketTextureStageState)),
              .count = static_cast<std::uint32_t>(tssCount),
              .payloadOffset = dataCursor,
              .byteSize = byteSize,
          };
          std::size_t outCursor = dataCursor;
          tss.forEach(
              [&](TextureStageIndex stage, TextureStageStateType type, std::uint32_t value) noexcept {
                const D9CDrawPacketTextureStageState row{rawSlot(stage), rawSlot(type), value};
                std::memcpy(recBase + outCursor, &row, sizeof(row));
                outCursor += sizeof(row);
              });
          dataCursor += byteSize;
        }
        if (smpCount != 0u) {
          const std::uint32_t byteSize =
              static_cast<std::uint32_t>(smpCount * sizeof(D9CDrawPacketSamplerState));
          tablePtr[secIdx++] = {
              .kind = D9C_COMMAND_CHUNK_SECTION_SAMPLER_STATE,
              .elementSize = static_cast<std::uint16_t>(sizeof(D9CDrawPacketSamplerState)),
              .count = static_cast<std::uint32_t>(smpCount),
              .payloadOffset = dataCursor,
              .byteSize = byteSize,
          };
          std::size_t outCursor = dataCursor;
          samplers.forEach(
              [&](SamplerIndex sampler, SamplerStateType type, std::uint32_t value) noexcept {
                const D9CDrawPacketSamplerState row{rawSlot(sampler), rawSlot(type), value};
                std::memcpy(recBase + outCursor, &row, sizeof(row));
                outCursor += sizeof(row);
              });
          dataCursor += byteSize;
        }
        if (tfCount != 0u) {
          const std::uint32_t byteSize =
              static_cast<std::uint32_t>(tfCount * sizeof(D9CDrawPacketTransform));
          tablePtr[secIdx++] = {
              .kind = D9C_COMMAND_CHUNK_SECTION_TRANSFORM,
              .elementSize = static_cast<std::uint16_t>(sizeof(D9CDrawPacketTransform)),
              .count = static_cast<std::uint32_t>(tfCount),
              .payloadOffset = dataCursor,
              .byteSize = byteSize,
          };
          std::size_t outCursor = dataCursor;
          transforms.forEach([&](TransformState state, const D9CMatrix& matrix) noexcept {
            const D9CDrawPacketTransform row{rawSlot(state), 0u, matrix};
            std::memcpy(recBase + outCursor, &row, sizeof(row));
            outCursor += sizeof(row);
          });
          dataCursor += byteSize;
        }
        if (ltCount != 0u) {
          const std::uint32_t byteSize =
              static_cast<std::uint32_t>(ltCount * sizeof(D9CCommandChunkWireLight));
          tablePtr[secIdx++] = {
              .kind = D9C_COMMAND_CHUNK_SECTION_LIGHT,
              .elementSize = static_cast<std::uint16_t>(sizeof(D9CCommandChunkWireLight)),
              .count = static_cast<std::uint32_t>(ltCount),
              .payloadOffset = dataCursor,
              .byteSize = byteSize,
          };
          std::size_t outCursor = dataCursor;
          for (std::uint32_t m = ltMask; m != 0u; m &= m - 1u) {
            const auto slot = static_cast<std::uint32_t>(std::countr_zero(m));
            const D9CCommandChunkWireLight row{
                .slot = slot, .reserved0 = 0u, .light = shadow.lightShadow()[slot]};
            std::memcpy(recBase + outCursor, &row, sizeof(row));
            outCursor += sizeof(row);
          }
          dataCursor += byteSize;
        }
        if (leCount != 0u) {
          const std::uint32_t byteSize =
              static_cast<std::uint32_t>(leCount * sizeof(D9CCommandChunkWireLightEnable));
          tablePtr[secIdx++] = {
              .kind = D9C_COMMAND_CHUNK_SECTION_LIGHT_ENABLE,
              .elementSize = static_cast<std::uint16_t>(sizeof(D9CCommandChunkWireLightEnable)),
              .count = static_cast<std::uint32_t>(leCount),
              .payloadOffset = dataCursor,
              .byteSize = byteSize,
          };
          const auto enabled = shadow.pendingLightEnableMask();
          std::size_t outCursor = dataCursor;
          for (std::uint32_t m = leMask; m != 0u; m &= m - 1u) {
            const auto slot = static_cast<std::uint32_t>(std::countr_zero(m));
            const D9CCommandChunkWireLightEnable row{.slot = slot,
                                                     .enabled = (enabled & (1u << slot)) != 0u};
            std::memcpy(recBase + outCursor, &row, sizeof(row));
            outCursor += sizeof(row);
          }
          dataCursor += byteSize;
        }
      }
      for (std::uint32_t k = 0u; k < D9C_DRAW_PACKET_CONST_DELTA_COUNT; ++k) {
        const auto& desc = constDescs[k];
        if (!desc.active) continue;
        const std::uint32_t byteSize =
            static_cast<std::uint32_t>(sizeof(D9CCommandChunkWireConstantRange) + desc.regBytes);
        tablePtr[secIdx++] = {
            .kind = desc.sectionKind,
            .elementSize = desc.elemSize,
            .count = desc.registerCount,
            .payloadOffset = dataCursor,
            .byteSize = byteSize,
        };
        const D9CCommandChunkWireConstantRange hdr{
            .startRegister = desc.startRegister,
            .registerCount = desc.registerCount,
        };
        std::memcpy(recBase + dataCursor, &hdr, sizeof(hdr));
        std::memcpy(recBase + dataCursor + sizeof(hdr),
                    desc.shadow->values.data() +
                        static_cast<std::size_t>(desc.startRegister) * desc.elemSize,
                    desc.regBytes);
        dataCursor += byteSize;
      }
      if (upIdxBytes != 0u) {
        tablePtr[secIdx++] = {
            .kind = D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA,
            .elementSize = static_cast<std::uint16_t>(sizeof(std::byte)),
            .count = static_cast<std::uint32_t>(upIdxBytes),
            .payloadOffset = dataCursor,
            .byteSize = static_cast<std::uint32_t>(upIdxBytes),
        };
        std::memcpy(recBase + dataCursor, upPayloads.upIndex.data(), upIdxBytes);
        dataCursor += static_cast<std::uint32_t>(upIdxBytes);
      }
      if (upVtxBytes != 0u) {
        if (upPadBetween != 0u) {
          std::fill_n(recBase + dataCursor, upPadBetween, std::byte{0});
          dataCursor += static_cast<std::uint32_t>(upPadBetween);
        }
        tablePtr[secIdx++] = {
            .kind = D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA,
            .elementSize = static_cast<std::uint16_t>(sizeof(std::byte)),
            .count = static_cast<std::uint32_t>(upVtxBytes),
            .payloadOffset = dataCursor,
            .byteSize = static_cast<std::uint32_t>(upVtxBytes),
        };
        std::memcpy(recBase + dataCursor, upPayloads.upVertex.data(), upVtxBytes);
        dataCursor += static_cast<std::uint32_t>(upVtxBytes);
      }
      if (umaBankBytes != 0u) {
        if (umaPadBefore != 0u) {
          std::fill_n(recBase + dataCursor, umaPadBefore, std::byte{0});
          dataCursor += static_cast<std::uint32_t>(umaPadBefore);
        }
        tablePtr[secIdx++] = {
            .kind = D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK,
            .elementSize = static_cast<std::uint16_t>(sizeof(D9CCommandChunkWireUmaConstBank)),
            .count = static_cast<std::uint32_t>(umaConstBanks.size()),
            .payloadOffset = dataCursor,
            .byteSize = static_cast<std::uint32_t>(umaBankBytes),
        };
        std::memcpy(recBase + dataCursor, umaConstBanks.data(), umaBankBytes);
        dataCursor += static_cast<std::uint32_t>(umaBankBytes);
      }

      const std::size_t nextHandles = emissionHandleCount_ + localHandleCount;
      if (nextHandles > std::numeric_limits<std::uint32_t>::max() ||
          !fitsStagedWire(nextHandles, nextPayload)) {
        handleScratch.capacityRejected = true;
        return abortMaterialization(AdmissionFailure::Capacity);
      }
      const auto layout = planExactCommandChunkLayout(static_cast<std::uint32_t>(recordCount_ + 1u),
                                                      static_cast<std::uint32_t>(nextHandles),
                                                      static_cast<std::uint32_t>(nextPayload));
      if (!layout.valid() || layout.totalBytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES) {
        handleScratch.capacityRejected = true;
        return abortMaterialization(AdmissionFailure::Capacity);
      }
      if (directSlotBase_ != nullptr && payloadFirstTotalBytes(recordCount_ + 1u, nextHandles,
                                                               nextPayload) > directSlotCapacity_) {
        if (recordCount_ > 0u || nextPayload > Storage::maxWirePayloadBytes) {
          handleScratch.capacityRejected = true;
          return abortMaterialization(AdmissionFailure::Capacity);
        }
        std::byte* const fallbackPayload = storage_->ensureCanonicalPayload();
        if (!fallbackPayload) {
          handleScratch.capacityRejected = true;
          return abortMaterialization(AdmissionFailure::Capacity);
        }
        std::memcpy(fallbackPayload, directSlotBase_ + kPayloadFirstArenaOffset, nextPayload);
        clearDirectRingSlot();
      }

      if (localHandleCount != 0u) {
        std::memcpy(storage_->wireHandles.data() + emissionHandleCount_, localHandles.data(),
                    localHandleCount * sizeof(D9CCommandChunkWireHandleEntry));
      }
      storage_->wireRecords[recordCount_] = {
          .type = recordType,
          .flags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
          .payloadOffset = static_cast<std::uint32_t>(aligned),
          .payloadSize = static_cast<std::uint32_t>(recordPayloadBytes),
          .firstHandle = static_cast<std::uint32_t>(emissionHandleCount_),
          .handleCount = localHandleCount,
          .reserved0 = 0u,
          .reserved1 = 0u,
      };
      storage_->records[recordCount_] = {
          .producer = producer,
          .recordType = recordType,
          .recordFlags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
          .sourceOrdinal = sourceOrdinal,
          .recordOrdinal = recordOrdinal,
      };
      ++recordCount_;
      emissionHandleCount_ = nextHandles;
      emissionPayloadBytes_ = nextPayload;
      semanticBytes_ += constSemanticBytes + upSemanticBytes;
      sparseCounts_.values[kRenderStates] += rsCount;
      sparseCounts_.values[kTextures] += texCount;
      sparseCounts_.values[kStreams] += streamCount;
      sparseCounts_.values[kShaders] += shaderCount;
      sparseCounts_.values[kVertexInputs] += viCount;
      sparseCounts_.values[kIndexBuffers] += ibCount;
      if (__builtin_expect(anyCold, 0)) {
        sparseCounts_.values[kRenderTargets] += rtCount;
        sparseCounts_.values[kDepthStencils] += dsCount;
        sparseCounts_.values[kViewports] += vpCount;
        sparseCounts_.values[kScissors] += scCount;
        sparseCounts_.values[kMaterials] += matCount;
        sparseCounts_.values[kClipPlanes] += cpCount;
        sparseCounts_.values[kTextureStageStates] += tssCount;
        sparseCounts_.values[kSamplerStates] += smpCount;
        sparseCounts_.values[kTransforms] += tfCount;
        sparseCounts_.values[kLights] += ltCount;
        sparseCounts_.values[kLightEnables] += leCount;
      }
      lastSourceOrdinal_ = sourceOrdinal;
      lastRecordOrdinal_ = recordOrdinal;

      auto consumer = shadow.consume();
      if (rsCount != 0u) consumer.acceptAllRenderStates();
      if (texMask != 0u) consumer.acceptTextureMask(texMask);
      if (streamMask != 0u) consumer.acceptStreamMask(streamMask);
      if ((shaderMask & 1u) != 0u) consumer.acceptVertexShader();
      if ((shaderMask & 2u) != 0u) consumer.acceptPixelShader();
      if (vertexInput) {
        if (vertexInputKind == D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION) {
          consumer.acceptVertexDeclaration();
        } else {
          consumer.acceptFvf();
        }
      }
      if (emitIndex) consumer.acceptIndexBuffer();
      if (__builtin_expect(anyCold, 0)) {
        if (rtMask != 0u) consumer.acceptRenderTargetMask(rtMask);
        if (dsCount != 0u) consumer.acceptDepthStencil();
        if (vpCount != 0u) consumer.acceptViewport();
        if (scCount != 0u) consumer.acceptScissor();
        if (matCount != 0u) consumer.acceptMaterial();
        if (cpMask != 0u) consumer.acceptClipPlaneMask(cpMask);
        if (tssCount != 0u) consumer.acceptAllTextureStageStates();
        if (smpCount != 0u) consumer.acceptAllSamplerStates();
        if (tfCount != 0u) consumer.acceptAllTransforms();
        if (ltMask != 0u) consumer.acceptLightMask(ltMask);
        if (leMask != 0u) consumer.acceptLightEnableMask(leMask);
      }
      for (std::uint32_t k = 0u; k < D9C_DRAW_PACKET_CONST_DELTA_COUNT; ++k) {
        const auto& desc = constDescs[k];
        if (desc.active) {
          desc.shadow->clearDirtyRange(desc.startRegister,
                                       desc.startRegister + desc.registerCount);
        }
      }
      clearUmaConstDirtyBatch(constants, umaConstBanks);
      outReceipt.emittedStreamMask = streamMask;
      outReceipt.hasIndexedReceipt = emitIndex;
      outReceipt.indexedReceiptWire = ibWire;
      outReceipt.indexedReceiptBound = ibBound;
      return true;
  }

  static constexpr std::size_t kPayloadFirstArenaOffset = 64u;

  bool attachDirectRingSlot(std::byte* slotBase, std::size_t slotCapacity,
                            std::uint32_t slotIndex) noexcept {
    if (!ready_ || recordCount_ != 0u || emissionPayloadBytes_ != 0u || slotBase == nullptr ||
        slotCapacity <= kPayloadFirstArenaOffset ||
        reinterpret_cast<std::uintptr_t>(slotBase) % 16u != 0u) {
      return false;
    }
    directSlotBase_ = slotBase;
    directSlotCapacity_ = slotCapacity;
    directSlotIndex_ = slotIndex;
    return true;
  }

  void clearDirectRingSlot() noexcept {
    directSlotBase_ = nullptr;
    directSlotCapacity_ = 0u;
    directSlotIndex_ = D9C_SHARED_QUERY_INVALID_SLOT;
  }

  bool hasDirectRingSlot() const noexcept { return directSlotBase_ != nullptr; }
  std::uint32_t directRingSlotIndex() const noexcept { return directSlotIndex_; }

  bool detachDirectRingSlotToLocal() noexcept {
    if (directSlotBase_ == nullptr) return true;
    if (emissionPayloadBytes_ > Storage::maxWirePayloadBytes ||
        kPayloadFirstArenaOffset + emissionPayloadBytes_ > directSlotCapacity_) {
      return false;
    }
    if (emissionPayloadBytes_ != 0u) {
      std::byte* const fallbackPayload = storage_->ensureCanonicalPayload();
      if (!fallbackPayload) return false;
      std::memcpy(fallbackPayload, directSlotBase_ + kPayloadFirstArenaOffset,
                  emissionPayloadBytes_);
    }
    clearDirectRingSlot();
    return true;
  }

  bool tryAppendCommitSharedUploadRanges(std::span<const D9CBufferRangeUpload> ranges,
                                         std::uint64_t newProducerCursor,
                                         std::uint64_t sourceOrdinal,
                                         std::uint64_t recordOrdinal) noexcept {
    lastAdmissionFailure_ = AdmissionFailure::None;
    if (!ready_) {
      lastAdmissionFailure_ = AdmissionFailure::Unavailable;
      return false;
    }
    const auto* const rule = recordRule(D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES);
    if (ranges.empty() || sourceOrdinal == 0u || recordOrdinal == 0u || rule == nullptr) {
      lastAdmissionFailure_ = AdmissionFailure::Header;
      return false;
    }
    if (recordCount_ >= MaxRecords || recordCount_ >= Storage::maxWireRecords) {
      lastAdmissionFailure_ = AdmissionFailure::Capacity;
      return false;
    }
    if (!validAdmissionEnvelope(PeSemanticProducerKind::CommitSharedUploadRanges,
                                D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES,
                                D9C_COMMAND_CHUNK_RECORD_FLAG_NONE, sourceOrdinal, recordOrdinal,
                                rule, true)) {
      lastAdmissionFailure_ = AdmissionFailure::Header;
      return false;
    }
    if (ranges.size() > (std::numeric_limits<std::size_t>::max() -
                         sizeof(D9CCommandRecordCommitSharedUploadRanges)) /
                            sizeof(D9CBufferRangeUpload)) {
      lastAdmissionFailure_ = AdmissionFailure::Capacity;
      return false;
    }
    const std::size_t kPayloadBytes = sizeof(D9CCommandRecordCommitSharedUploadRanges) +
                                      ranges.size() * sizeof(D9CBufferRangeUpload);
    std::size_t aligned = 0u;
    if (emissionHandleCount_ > Storage::maxWireHandles ||
        !alignEmission(emissionPayloadBytes_, rule->payloadAlignment, aligned) ||
        aligned > Storage::maxWirePayloadBytes ||
        kPayloadBytes > Storage::maxWirePayloadBytes - aligned ||
        aligned > std::numeric_limits<std::uint32_t>::max() ||
        kPayloadBytes > std::numeric_limits<std::uint32_t>::max()) {
      lastAdmissionFailure_ = AdmissionFailure::Capacity;
      return false;
    }
    const std::size_t nextPayload = aligned + kPayloadBytes;
    if (nextPayload > std::numeric_limits<std::uint32_t>::max() ||
        !fitsStagedWire(emissionHandleCount_, nextPayload)) {
      lastAdmissionFailure_ = AdmissionFailure::Capacity;
      return false;
    }
    const auto layout = planExactCommandChunkLayout(
        static_cast<std::uint32_t>(recordCount_ + 1u),
        static_cast<std::uint32_t>(emissionHandleCount_), static_cast<std::uint32_t>(nextPayload));
    if (!layout.valid() || layout.totalBytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES) {
      lastAdmissionFailure_ = AdmissionFailure::Capacity;
      return false;
    }
    if (!ensureDirectSlotFitsBeforeWrite(recordCount_ + 1u, emissionHandleCount_, nextPayload)) {
      lastAdmissionFailure_ = AdmissionFailure::Capacity;
      return false;
    }
    std::byte* const base = payloadArenaPtr();
    if (aligned > emissionPayloadBytes_) {
      std::fill_n(base + emissionPayloadBytes_, aligned - emissionPayloadBytes_, std::byte{0});
    }
    const D9CCommandRecordCommitSharedUploadRanges wireHeader{
        .rangeCount = static_cast<std::uint32_t>(ranges.size()),
        .reserved0 = 0u,
        .newProducerCursor = newProducerCursor,
    };
    std::memcpy(base + aligned, &wireHeader, sizeof(wireHeader));
    std::memcpy(base + aligned + sizeof(wireHeader), ranges.data(),
                ranges.size() * sizeof(D9CBufferRangeUpload));
    storage_->wireRecords[recordCount_] = {
        .type = D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES,
        .flags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
        .payloadOffset = static_cast<std::uint32_t>(aligned),
        .payloadSize = static_cast<std::uint32_t>(kPayloadBytes),
        .firstHandle = static_cast<std::uint32_t>(emissionHandleCount_),
        .handleCount = 0u,
        .reserved0 = 0u,
        .reserved1 = 0u,
    };
    storage_->records[recordCount_] = {
        .producer = PeSemanticProducerKind::CommitSharedUploadRanges,
        .recordType = D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES,
        .recordFlags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
        .sourceOrdinal = sourceOrdinal,
        .recordOrdinal = recordOrdinal,
    };
    ++recordCount_;
    emissionPayloadBytes_ = nextPayload;
    lastSourceOrdinal_ = sourceOrdinal;
    lastRecordOrdinal_ = recordOrdinal;
    return true;
  }

  bool tryAppendUploadTextureSubresource(const TextureRef& tex, std::uint32_t subresource,
                                         std::uint32_t ringOffset, std::uint32_t byteSize,
                                         std::uint32_t rowPitch, std::uint32_t width,
                                         std::uint32_t height, std::uint64_t newProducerCursor,
                                         std::uint64_t sourceOrdinal,
                                         std::uint64_t recordOrdinal) noexcept {
    lastAdmissionFailure_ = AdmissionFailure::None;
    if (!ready_) {
      lastAdmissionFailure_ = AdmissionFailure::Unavailable;
      return false;
    }
    const auto* const rule = recordRule(D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE);
    if (!tex.valid() || byteSize == 0u || width == 0u || height == 0u || rowPitch == 0u ||
        sourceOrdinal == 0u || recordOrdinal == 0u || rule == nullptr) {
      lastAdmissionFailure_ = AdmissionFailure::Header;
      return false;
    }
    if (recordCount_ >= MaxRecords || recordCount_ >= Storage::maxWireRecords ||
        emissionHandleCount_ >= Storage::maxWireHandles) {
      lastAdmissionFailure_ = AdmissionFailure::Capacity;
      return false;
    }
    if (!validAdmissionEnvelope(PeSemanticProducerKind::UploadTextureSubresource,
                                D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE,
                                D9C_COMMAND_CHUNK_RECORD_FLAG_NONE, sourceOrdinal, recordOrdinal,
                                rule, true)) {
      lastAdmissionFailure_ = AdmissionFailure::Header;
      return false;
    }
    constexpr std::size_t kPayloadBytes = sizeof(D9CCommandRecordUploadTextureSubresource);
    std::size_t aligned = 0u;
    if (!alignEmission(emissionPayloadBytes_, rule->payloadAlignment, aligned) ||
        aligned > Storage::maxWirePayloadBytes ||
        kPayloadBytes > Storage::maxWirePayloadBytes - aligned ||
        aligned > std::numeric_limits<std::uint32_t>::max()) {
      lastAdmissionFailure_ = AdmissionFailure::Capacity;
      return false;
    }
    const std::size_t nextPayload = aligned + kPayloadBytes;
    const std::size_t nextHandles = emissionHandleCount_ + 1u;
    if (nextPayload > std::numeric_limits<std::uint32_t>::max() ||
        !fitsStagedWire(nextHandles, nextPayload)) {
      lastAdmissionFailure_ = AdmissionFailure::Capacity;
      return false;
    }
    const auto layout = planExactCommandChunkLayout(static_cast<std::uint32_t>(recordCount_ + 1u),
                                                    static_cast<std::uint32_t>(nextHandles),
                                                    static_cast<std::uint32_t>(nextPayload));
    if (!layout.valid() || layout.totalBytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES) {
      lastAdmissionFailure_ = AdmissionFailure::Capacity;
      return false;
    }
    if (!ensureDirectSlotFitsBeforeWrite(recordCount_ + 1u, nextHandles, nextPayload)) {
      lastAdmissionFailure_ = AdmissionFailure::Capacity;
      return false;
    }
    auto acquired = retainer_.beginAcquire();
    if (!retainer_.retainTexture(static_cast<D9CTexture*>(tex.object), acquired,
                                 warmRetainerCapacity)) {
      retainer_.rollback(acquired);
      lastAdmissionFailure_ = AdmissionFailure::Capacity;
      return false;
    }
    const std::uint32_t handleIdx = static_cast<std::uint32_t>(emissionHandleCount_);
    storage_->wireHandles[handleIdx] = {
        .kind = tex.identity.kind,
        .generation = tex.identity.generation,
        .objectId = tex.identity.objectId,
    };
    std::byte* const base = payloadArenaPtr();
    if (aligned > emissionPayloadBytes_) {
      std::fill_n(base + emissionPayloadBytes_, aligned - emissionPayloadBytes_, std::byte{0});
    }
    const D9CCommandRecordUploadTextureSubresource wireRec{
        .textureHandleIndex = handleIdx,
        .subresource = subresource,
        .ringOffset = ringOffset,
        .byteSize = byteSize,
        .rowPitch = rowPitch,
        .width = width,
        .height = height,
        .reserved0 = 0u,
        .newProducerCursor = newProducerCursor,
    };
    std::memcpy(base + aligned, &wireRec, sizeof(wireRec));
    storage_->wireRecords[recordCount_] = {
        .type = D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE,
        .flags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
        .payloadOffset = static_cast<std::uint32_t>(aligned),
        .payloadSize = static_cast<std::uint32_t>(kPayloadBytes),
        .firstHandle = handleIdx,
        .handleCount = 1u,
        .reserved0 = 0u,
        .reserved1 = 0u,
    };
    storage_->records[recordCount_] = {
        .producer = PeSemanticProducerKind::UploadTextureSubresource,
        .recordType = D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE,
        .recordFlags = D9C_COMMAND_CHUNK_RECORD_FLAG_NONE,
        .sourceOrdinal = sourceOrdinal,
        .recordOrdinal = recordOrdinal,
    };
    ++recordCount_;
    emissionHandleCount_ = nextHandles;
    emissionPayloadBytes_ = nextPayload;
    lastSourceOrdinal_ = sourceOrdinal;
    lastRecordOrdinal_ = recordOrdinal;
    return true;
  }

