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
    if (phaseObserver_ != nullptr) {
      lastAdmissionFailure_ = AdmissionFailure::Unavailable;
      return false;
    }
    return recordAdmission([&]() noexcept {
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
    });
  }

  // Fast path for DrawPrimitive / DrawIndexedPrimitive when no handle-bearing
  // bindings (textures, streams, shaders, vertex input, index buffer, RT, DS)
  // or cold hot states (material, clip planes, transforms, lights) are dirty
  // and chunk stream/index retention is already satisfied. Materializes up to
  // 11 scalar/constant sections directly into canonicalPayload without
  // building a SparseStatePlan, staging copy, or identity witness.
  bool tryAppendHandleFreeDrawRecord(PeSemanticProducerKind producer, std::uint32_t recordType,
                                     const D9CCommandChunkWireDrawHeader& drawHeader,
                                     PeHotStateShadow& shadow, PeConstShadowBlock& constants,
                                     bool inlineConstDelta, std::uint64_t sourceOrdinal,
                                     std::uint64_t recordOrdinal) noexcept {
    if (phaseObserver_ != nullptr) {
      lastAdmissionFailure_ = AdmissionFailure::Unavailable;
      return false;
    }
    return recordAdmission([&]() noexcept {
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
      if (shadow.hasPendingHandleOrColdHotState()) {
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

      const auto renderStates = shadow.pendingRenderStatesTyped();
      const auto tss = shadow.pendingTssTyped();
      const auto samplers = shadow.pendingSamplerStatesTyped();
      const std::size_t rsCount = renderStates.size();
      const std::size_t vpCount = shadow.pendingViewport() ? 1u : 0u;
      const std::size_t scCount = shadow.pendingScissor() ? 1u : 0u;
      const std::size_t tssCount = tss.size();
      const std::size_t smpCount = samplers.size();

      if (rsCount > D9C_DRAW_PACKET_MAX_RENDER_STATES || tssCount > D9C_DRAW_PACKET_MAX_TSS ||
          smpCount > D9C_DRAW_PACKET_MAX_SAMPLER) {
        lastAdmissionFailure_ = AdmissionFailure::Malformed;
        return false;
      }
      if (rsCount > MaxSparseValues - sparseCounts_.values[kRenderStates] ||
          vpCount > MaxSparseValues - sparseCounts_.values[kViewports] ||
          scCount > MaxSparseValues - sparseCounts_.values[kScissors] ||
          tssCount > MaxSparseValues - sparseCounts_.values[kTextureStageStates] ||
          smpCount > MaxSparseValues - sparseCounts_.values[kSamplerStates]) {
        lastAdmissionFailure_ = AdmissionFailure::Capacity;
        return false;
      }

      struct ConstRangeDesc {
        std::uint16_t sectionKind;
        std::uint16_t elemSize;
        ConstShadow* shadow;
        std::uint32_t startRegister;
        std::uint32_t registerCount;
        std::size_t regBytes;
        bool active;
      };
      ConstRangeDesc constDescs[D9C_DRAW_PACKET_CONST_DELTA_COUNT] = {
          {D9C_COMMAND_CHUNK_SECTION_VS_CONST_F, 16u, &constants.vsConstF, 0u, 0u, 0u, false},
          {D9C_COMMAND_CHUNK_SECTION_VS_CONST_I, 16u, &constants.vsConstI, 0u, 0u, 0u, false},
          {D9C_COMMAND_CHUNK_SECTION_VS_CONST_B, 4u, &constants.vsConstB, 0u, 0u, 0u, false},
          {D9C_COMMAND_CHUNK_SECTION_PS_CONST_F, 16u, &constants.psConstF, 0u, 0u, 0u, false},
          {D9C_COMMAND_CHUNK_SECTION_PS_CONST_I, 16u, &constants.psConstI, 0u, 0u, 0u, false},
          {D9C_COMMAND_CHUNK_SECTION_PS_CONST_B, 4u, &constants.psConstB, 0u, 0u, 0u, false},
      };
      std::size_t constSemanticBytes = 0u;
      std::uint32_t sectionCount = 0u;
      if (rsCount != 0u) ++sectionCount;
      if (vpCount != 0u) ++sectionCount;
      if (scCount != 0u) ++sectionCount;
      if (tssCount != 0u) ++sectionCount;
      if (smpCount != 0u) ++sectionCount;
      if (inlineConstDelta) {
        for (std::uint32_t k = 0u; k < D9C_DRAW_PACKET_CONST_DELTA_COUNT; ++k) {
          auto& desc = constDescs[k];
          if (!desc.shadow->dirty()) continue;
          const std::uint32_t start = desc.shadow->dirtyStart;
          const std::uint32_t count = desc.shadow->dirtyEnd - start;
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

      std::size_t sectionDataBytes = 0u;
      sectionDataBytes += rsCount * sizeof(D9CCommandChunkWireRenderState);
      sectionDataBytes += vpCount * sizeof(D9CViewport);
      sectionDataBytes += scCount * sizeof(D9CRect);
      sectionDataBytes += tssCount * sizeof(D9CDrawPacketTextureStageState);
      sectionDataBytes += smpCount * sizeof(D9CDrawPacketSamplerState);
      for (const auto& desc : constDescs) {
        if (desc.active) {
          sectionDataBytes += sizeof(D9CCommandChunkWireConstantRange) + desc.regBytes;
        }
      }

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
      const auto layout =
          planExactCommandChunkLayout(static_cast<std::uint32_t>(recordCount_ + 1u),
                                      static_cast<std::uint32_t>(emissionHandleCount_),
                                      static_cast<std::uint32_t>(nextPayload));
      if (!layout.valid() || layout.totalBytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES) {
        lastAdmissionFailure_ = AdmissionFailure::Capacity;
        return false;
      }

      if (!ensureDirectSlotFitsBeforeWrite(recordCount_ + 1u, emissionHandleCount_, nextPayload)) {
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
      semanticBytes_ += constSemanticBytes;
      sparseCounts_.values[kRenderStates] += rsCount;
      sparseCounts_.values[kViewports] += vpCount;
      sparseCounts_.values[kScissors] += scCount;
      sparseCounts_.values[kTextureStageStates] += tssCount;
      sparseCounts_.values[kSamplerStates] += smpCount;
      lastSourceOrdinal_ = sourceOrdinal;
      lastRecordOrdinal_ = recordOrdinal;

      auto consumer = shadow.consume();
      if (rsCount != 0u) consumer.acceptAllRenderStates();
      if (vpCount != 0u) consumer.acceptViewport();
      if (scCount != 0u) consumer.acceptScissor();
      if (tssCount != 0u) consumer.acceptAllTextureStageStates();
      if (smpCount != 0u) consumer.acceptAllSamplerStates();
      for (auto& desc : constDescs) {
        if (desc.active) desc.shadow->clear();
      }
      return true;
    });
  }

  struct PeDirectSparseDrawReceipt {
    std::uint32_t emittedStreamMask = 0u;
    bool hasIndexedReceipt = false;
    std::uint64_t indexedReceiptWire = 0u;
    bool indexedReceiptBound = false;
  };

  // Single-pass fast path for ordinary handle-bearing DrawPrimitive /
  // DrawIndexedPrimitive without cold FFP state (material, clip planes,
  // transforms, lights) or full-snapshot mode. Deduplicates handles within the
  // record, resolves warm pins in pinIndex_, retains new pins atomically, and
  // writes canonicalPayload + wireHandles + wireRecords in one pass.
  bool tryAppendDirectSparseDrawRecord(
      PeSemanticProducerKind producer, std::uint32_t recordType,
      const D9CCommandChunkWireDrawHeader& drawHeader, PeHotStateShadow& shadow,
      PeConstShadowBlock& constants, const PeBindingView& bindings, bool inlineConstDelta,
      std::uint32_t unretainedNonNullStreamMask, bool indexBufferKnown,
      std::uint64_t submittedIndexBufferWire, bool chunkRetainedIndexBuffer,
      std::uint64_t sourceOrdinal, std::uint64_t recordOrdinal,
      PeDirectSparseDrawReceipt& outReceipt, const PeDrawPayloads& upPayloads = {}) noexcept {
    outReceipt = {};
    if (phaseObserver_ != nullptr) {
      lastAdmissionFailure_ = AdmissionFailure::Unavailable;
      return false;
    }
    return recordAdmission([&]() noexcept {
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

      const auto renderStates = shadow.pendingRenderStatesTyped();
      const auto tss = shadow.pendingTssTyped();
      const auto samplers = shadow.pendingSamplerStatesTyped();
      const auto transforms = shadow.pendingTransformsTyped();
      const std::size_t rsCount = renderStates.size();
      const std::size_t texCount = static_cast<std::size_t>(std::popcount(texMask));
      const std::uint32_t streamMask = isUp ? 0u : (pendingStreamMask | addedStreamMask);
      const std::size_t streamCount = static_cast<std::size_t>(std::popcount(streamMask));
      const std::uint32_t shaderMask =
          (shadow.pendingVs() ? 1u : 0u) | (shadow.pendingPs() ? 2u : 0u);
      const std::size_t shaderCount = static_cast<std::size_t>(std::popcount(shaderMask));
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
      const std::uint32_t rtMask = shadow.pendingRtMask() & kAllRts;
      const std::size_t rtCount = static_cast<std::size_t>(std::popcount(rtMask));
      const std::size_t dsCount = shadow.pendingDs() ? 1u : 0u;
      const std::size_t vpCount = shadow.pendingViewport() ? 1u : 0u;
      const std::size_t scCount = shadow.pendingScissor() ? 1u : 0u;
      const std::size_t matCount = shadow.pendingMaterial() ? 1u : 0u;
      const std::uint32_t cpMask = shadow.pendingClipPlaneMask() & 0x3fu;
      const std::size_t cpCount = static_cast<std::size_t>(std::popcount(cpMask));
      const std::size_t tssCount = tss.size();
      const std::size_t smpCount = samplers.size();
      const std::size_t tfCount = transforms.size();
      constexpr std::uint32_t kAllLights = (1u << D9C_DRAW_PACKET_MAX_LIGHTS) - 1u;
      const std::uint32_t ltMask = shadow.pendingLightSlotMask() & kAllLights;
      const std::size_t ltCount = static_cast<std::size_t>(std::popcount(ltMask));
      const std::uint32_t leMask = shadow.pendingLightEnableValidMask() & kAllLights;
      const std::size_t leCount = static_cast<std::size_t>(std::popcount(leMask));
      const std::size_t upIdxBytes = isIndexedUp ? upPayloads.upIndex.size() : 0u;
      const std::size_t upVtxBytes = isUp ? upPayloads.upVertex.size() : 0u;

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
          (vertexInput && vertexInputKind == D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION &&
           !usable(bindings.vdecl, D9C_CHUNK_HANDLE_KIND_VERTEX_DECL)) ||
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

      if (rsCount > D9C_DRAW_PACKET_MAX_RENDER_STATES || tssCount > D9C_DRAW_PACKET_MAX_TSS ||
          smpCount > D9C_DRAW_PACKET_MAX_SAMPLER || tfCount > D9C_DRAW_PACKET_MAX_TRANSFORMS) {
        lastAdmissionFailure_ = AdmissionFailure::Malformed;
        return false;
      }
      if (rsCount > MaxSparseValues - sparseCounts_.values[kRenderStates] ||
          texCount > MaxSparseValues - sparseCounts_.values[kTextures] ||
          streamCount > MaxSparseValues - sparseCounts_.values[kStreams] ||
          shaderCount > MaxSparseValues - sparseCounts_.values[kShaders] ||
          viCount > MaxSparseValues - sparseCounts_.values[kVertexInputs] ||
          ibCount > MaxSparseValues - sparseCounts_.values[kIndexBuffers] ||
          rtCount > MaxSparseValues - sparseCounts_.values[kRenderTargets] ||
          dsCount > MaxSparseValues - sparseCounts_.values[kDepthStencils] ||
          vpCount > MaxSparseValues - sparseCounts_.values[kViewports] ||
          scCount > MaxSparseValues - sparseCounts_.values[kScissors] ||
          matCount > MaxSparseValues - sparseCounts_.values[kMaterials] ||
          cpCount > MaxSparseValues - sparseCounts_.values[kClipPlanes] ||
          tssCount > MaxSparseValues - sparseCounts_.values[kTextureStageStates] ||
          smpCount > MaxSparseValues - sparseCounts_.values[kSamplerStates] ||
          tfCount > MaxSparseValues - sparseCounts_.values[kTransforms] ||
          ltCount > MaxSparseValues - sparseCounts_.values[kLights] ||
          leCount > MaxSparseValues - sparseCounts_.values[kLightEnables]) {
        lastAdmissionFailure_ = AdmissionFailure::Capacity;
        return false;
      }

      struct ConstRangeDesc {
        std::uint16_t sectionKind;
        std::uint16_t elemSize;
        ConstShadow* shadow;
        std::uint32_t startRegister;
        std::uint32_t registerCount;
        std::size_t regBytes;
        bool active;
      };
      ConstRangeDesc constDescs[D9C_DRAW_PACKET_CONST_DELTA_COUNT] = {
          {D9C_COMMAND_CHUNK_SECTION_VS_CONST_F, 16u, &constants.vsConstF, 0u, 0u, 0u, false},
          {D9C_COMMAND_CHUNK_SECTION_VS_CONST_I, 16u, &constants.vsConstI, 0u, 0u, 0u, false},
          {D9C_COMMAND_CHUNK_SECTION_VS_CONST_B, 4u, &constants.vsConstB, 0u, 0u, 0u, false},
          {D9C_COMMAND_CHUNK_SECTION_PS_CONST_F, 16u, &constants.psConstF, 0u, 0u, 0u, false},
          {D9C_COMMAND_CHUNK_SECTION_PS_CONST_I, 16u, &constants.psConstI, 0u, 0u, 0u, false},
          {D9C_COMMAND_CHUNK_SECTION_PS_CONST_B, 4u, &constants.psConstB, 0u, 0u, 0u, false},
      };
      std::size_t constSemanticBytes = 0u;
      std::uint32_t sectionCount =
          (rsCount != 0u) + (texCount != 0u) + (streamCount != 0u) + (shaderCount != 0u) +
          (viCount != 0u) + (ibCount != 0u) + (rtCount != 0u) + (dsCount != 0u) + (vpCount != 0u) +
          (scCount != 0u) + (matCount != 0u) + (cpCount != 0u) + (tssCount != 0u) +
          (smpCount != 0u) + (tfCount != 0u) + (ltCount != 0u) + (leCount != 0u) +
          (upIdxBytes != 0u) + (upVtxBytes != 0u);
      if (inlineConstDelta) {
        for (std::uint32_t k = 0u; k < D9C_DRAW_PACKET_CONST_DELTA_COUNT; ++k) {
          auto& desc = constDescs[k];
          if (!desc.shadow->dirty()) continue;
          const std::uint32_t start = desc.shadow->dirtyStart;
          const std::uint32_t count = desc.shadow->dirtyEnd - start;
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
      std::size_t upSemanticBytes = 0u;
      if (upIdxBytes > MaxSemanticBytes - constSemanticBytes - semanticBytes_ ||
          upVtxBytes > MaxSemanticBytes - constSemanticBytes - semanticBytes_ - upIdxBytes) {
        lastAdmissionFailure_ = AdmissionFailure::Capacity;
        return false;
      }
      upSemanticBytes = upIdxBytes + upVtxBytes;

      std::size_t sectionDataBytes = 0u;
      sectionDataBytes += rsCount * sizeof(D9CCommandChunkWireRenderState);
      sectionDataBytes += texCount * sizeof(D9CCommandChunkWireTextureBinding);
      sectionDataBytes += streamCount * sizeof(D9CCommandChunkWireStreamBinding);
      sectionDataBytes += shaderCount * sizeof(D9CCommandChunkWireShaderBinding);
      sectionDataBytes += viCount * sizeof(D9CCommandChunkWireVertexInput);
      sectionDataBytes += ibCount * sizeof(D9CCommandChunkWireIndexBinding);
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
      for (const auto& desc : constDescs) {
        if (desc.active) {
          sectionDataBytes += sizeof(D9CCommandChunkWireConstantRange) + desc.regBytes;
        }
      }
      sectionDataBytes += upIdxBytes + upPadBetween + upVtxBytes;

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

      const auto checkpoint = checkpointState();
      retainedCheckpoint_ = checkpoint.retained;
      std::array<D9CCommandChunkWireHandleEntry, kPeSemanticMaxBindingOccurrences> localHandles;
      std::array<const void*, kPeSemanticMaxBindingOccurrences> localObjects;
      std::array<std::uint32_t*, kPeSemanticMaxBindingOccurrences> assignedPinWireIndices;
      std::uint32_t localHandleCount = 0u;
      std::uint32_t assignedPinWireCount = 0u;
      bool capacityRejected = false;
      const bool dedupChunkHandles = (directSlotBase_ != nullptr);

      const auto acquireWireHandle =
          [&]<typename Object, typename Identity, typename PinArray, typename Retain>(
              const PeWireObjectRef& ref, PinArray& pins, std::size_t& pinCount, Retain retain,
              std::uint32_t& outWireIndex) noexcept -> bool {
        if (ref.object == nullptr) {
          outWireIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
          return true;
        }
        if (dedupChunkHandles) {
          auto& indexTable = pinIndex<Object, Identity>();
          bool found = false;
          std::size_t existingPin = 0u;
          if (!checkedPinHit(indexTable, pins, pinCount, ref.identity, ref.object, found,
                             existingPin)) {
            return false;
          }
          if (found) {
            if (pins[existingPin].chunkWireIndex != kPeSemanticNoSlot) {
              outWireIndex = pins[existingPin].chunkWireIndex;
              return true;
            }
          } else {
            if (pinCount >= MaxPins ||
                (!retainer_.hasHeadroom(1u, warmRetainerCapacity) &&
                 !retainer_.containsWireObject(ref.identity.kind, ref.object))) {
              capacityRejected = true;
              return false;
            }
            const Identity identity{.value = ref.identity};
            if (!retain(static_cast<Object*>(ref.object), retainedCheckpoint_)) {
              capacityRejected = !retainer_.hasHeadroom(1u, warmRetainerCapacity);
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
          if (localHandleCount >= kPeSemanticMaxBindingOccurrences ||
              localHandleCount >= Storage::maxWireHandles - emissionHandleCount_) {
            capacityRejected = true;
            return false;
          }
          localHandles[localHandleCount] = {
              .kind = ref.identity.kind,
              .generation = ref.identity.generation,
              .objectId = ref.identity.objectId,
          };
          localObjects[localHandleCount] = ref.object;
          outWireIndex = static_cast<std::uint32_t>(emissionHandleCount_ + localHandleCount);
          pins[existingPin].chunkWireIndex = outWireIndex;
          assignedPinWireIndices[assignedPinWireCount++] = &pins[existingPin].chunkWireIndex;
          ++localHandleCount;
          return true;
        }
        for (std::uint32_t k = 0u; k < localHandleCount; ++k) {
          const auto& h = localHandles[k];
          if (h.kind == ref.identity.kind && h.generation == ref.identity.generation &&
              h.objectId == ref.identity.objectId) {
            if (localObjects[k] != ref.object) {
              return false;
            }
            outWireIndex = static_cast<std::uint32_t>(emissionHandleCount_ + k);
            return true;
          }
        }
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
            capacityRejected = true;
            return false;
          }
          const Identity identity{.value = ref.identity};
          if (!retain(static_cast<Object*>(ref.object), retainedCheckpoint_)) {
            capacityRejected = !retainer_.hasHeadroom(1u, warmRetainerCapacity);
            return false;
          }
          const auto newPin = static_cast<std::uint32_t>(pinCount);
          pins[pinCount] = {.object = static_cast<Object*>(ref.object), .identity = identity};
          if (!insertPinIndex(indexTable, ref.identity, newPin, pinIndexGeneration_)) {
            return false;
          }
          ++pinCount;
        }
        if (localHandleCount >= kPeSemanticMaxBindingOccurrences ||
            localHandleCount >= Storage::maxWireHandles - emissionHandleCount_) {
          capacityRejected = true;
          return false;
        }
        localHandles[localHandleCount] = {
            .kind = ref.identity.kind,
            .generation = ref.identity.generation,
            .objectId = ref.identity.objectId,
        };
        localObjects[localHandleCount] = ref.object;
        outWireIndex = static_cast<std::uint32_t>(emissionHandleCount_ + localHandleCount);
        ++localHandleCount;
        return true;
      };

      const auto abortMaterialization = [&](AdmissionFailure failure) noexcept {
        lastAdmissionFailure_ = capacityRejected ? AdmissionFailure::Capacity : failure;
        for (std::uint32_t k = 0u; k < assignedPinWireCount; ++k) {
          *assignedPinWireIndices[k] = kPeSemanticNoSlot;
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
          if (!acquireWireHandle.template operator()<D9CTexture, PeSemanticTextureIdentity>(
                  bindings.textures[slot], storage_->textures, textureCount_, retainTextureFn(),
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
          if (!acquireWireHandle.template operator()<D9CBuffer, PeSemanticBufferIdentity>(
                  bindings.streams[slot].buffer, storage_->buffers, bufferCount_, retainBufferFn(),
                  row.handleIndex)) {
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
          if (!acquireWireHandle.template operator()<D9CShader, PeSemanticShaderIdentity>(
                  ref, storage_->shaders, shaderCount_, retainShaderFn(), row.handleIndex)) {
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
          if (!acquireWireHandle.template operator()<D9CVertexDecl, PeSemanticDeclarationIdentity>(
                  bindings.vdecl, storage_->declarations, declarationCount_, retainDeclarationFn(),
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
        if (!acquireWireHandle.template operator()<D9CBuffer, PeSemanticBufferIdentity>(
                bindings.indexBuffer, storage_->buffers, bufferCount_, retainBufferFn(),
                row.handleIndex)) {
          return abortMaterialization(AdmissionFailure::SparseIndexBuffers);
        }
        std::memcpy(recBase + dataCursor, &row, sizeof(row));
        dataCursor += byteSize;
      }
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
          if (!acquireWireHandle.template operator()<D9CSurface, PeSemanticSurfaceIdentity>(
                  bindings.renderTargets[slot], storage_->surfaces, surfaceCount_,
                  retainSurfaceFn(), row.handleIndex)) {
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
        if (!acquireWireHandle.template operator()<D9CSurface, PeSemanticSurfaceIdentity>(
                bindings.depthStencil, storage_->surfaces, surfaceCount_, retainSurfaceFn(),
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

      const std::size_t nextHandles = emissionHandleCount_ + localHandleCount;
      if (nextHandles > std::numeric_limits<std::uint32_t>::max() ||
          !fitsStagedWire(nextHandles, nextPayload)) {
        capacityRejected = true;
        return abortMaterialization(AdmissionFailure::Capacity);
      }
      const auto layout = planExactCommandChunkLayout(static_cast<std::uint32_t>(recordCount_ + 1u),
                                                      static_cast<std::uint32_t>(nextHandles),
                                                      static_cast<std::uint32_t>(nextPayload));
      if (!layout.valid() || layout.totalBytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES) {
        capacityRejected = true;
        return abortMaterialization(AdmissionFailure::Capacity);
      }
      if (directSlotBase_ != nullptr && payloadFirstTotalBytes(recordCount_ + 1u, nextHandles,
                                                               nextPayload) > directSlotCapacity_) {
        if (recordCount_ > 0u || nextPayload > Storage::maxWirePayloadBytes) {
          capacityRejected = true;
          return abortMaterialization(AdmissionFailure::Capacity);
        }
        std::byte* const fallbackPayload = storage_->ensureCanonicalPayload();
        if (!fallbackPayload) {
          capacityRejected = true;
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
      for (auto& desc : constDescs) {
        if (desc.active) desc.shadow->clear();
      }
      outReceipt.emittedStreamMask = streamMask;
      outReceipt.hasIndexedReceipt = emitIndex;
      outReceipt.indexedReceiptWire = ibWire;
      outReceipt.indexedReceiptBound = ibBound;
      return true;
    });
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
                                         std::uint32_t newProducerOffset,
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
        .newProducerOffset = newProducerOffset,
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
                                         std::uint32_t height, std::uint32_t newProducerOffset,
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
        .newProducerOffset = newProducerOffset,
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

