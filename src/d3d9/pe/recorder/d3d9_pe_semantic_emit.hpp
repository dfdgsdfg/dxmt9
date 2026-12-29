#pragma once

// Out-of-class member definitions for PeSemanticBatchOwner canonical
// emission and record-payload serialization (included at file scope by
// d3d9_pe_semantic_owner.hpp after class PeSemanticBatchOwner).

namespace dxmt9::d3d9::pe {

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues>
inline bool PeSemanticBatchOwner<MaxRecords, MaxPins, MaxSemanticBytes, MaxRects, MaxSparseValues>::
    emitDirectRingSlot(PeSemanticExactFixedEmission& out) const noexcept {
  out = {};
  if (!ready_ || directSlotBase_ == nullptr || recordCount_ == 0u || recordCount_ > MaxRecords ||
      emissionHandleCount_ > Storage::maxWireHandles ||
      emissionPayloadBytes_ > Storage::maxWirePayloadBytes ||
      recordCount_ > std::numeric_limits<std::uint32_t>::max() ||
      emissionHandleCount_ > std::numeric_limits<std::uint32_t>::max() ||
      emissionPayloadBytes_ > std::numeric_limits<std::uint32_t>::max()) {
    return false;
  }
  const std::size_t recordTableOffset =
      (kPayloadFirstArenaOffset + emissionPayloadBytes_ + 7u) & ~std::size_t(7u);
  const std::size_t recordBytes = recordCount_ * sizeof(D9CCommandChunkWireRecordHeader);
  const std::size_t handleTableOffset = recordTableOffset + recordBytes;
  const std::size_t handleBytes = emissionHandleCount_ * sizeof(D9CCommandChunkWireHandleEntry);
  const std::size_t totalBytes = handleTableOffset + handleBytes;
  if (totalBytes > directSlotCapacity_ || totalBytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES) {
    return false;
  }
  const D9CCommandChunkWireHeader header{
      .version = D9C_COMMAND_CHUNK_WIRE_VERSION,
      .headerSize = D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE,
      .recordHeaderSize = D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE,
      .handleEntrySize = D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE,
      .recordTableOffset = static_cast<std::uint32_t>(recordTableOffset),
      .recordCount = static_cast<std::uint32_t>(recordCount_),
      .handleTableOffset = static_cast<std::uint32_t>(handleTableOffset),
      .handleCount = static_cast<std::uint32_t>(emissionHandleCount_),
      .payloadArenaOffset = static_cast<std::uint32_t>(kPayloadFirstArenaOffset),
      .payloadArenaSize = static_cast<std::uint32_t>(emissionPayloadBytes_),
      .reserved0 = 0u,
      .reserved1 = 0u,
  };
  std::memcpy(directSlotBase_, &header, sizeof(header));
  std::fill_n(directSlotBase_ + sizeof(header), kPayloadFirstArenaOffset - sizeof(header),
              std::byte{0});
  const std::size_t payloadEnd = kPayloadFirstArenaOffset + emissionPayloadBytes_;
  if (recordTableOffset > payloadEnd) {
    std::fill_n(directSlotBase_ + payloadEnd, recordTableOffset - payloadEnd, std::byte{0});
  }
  if (recordBytes != 0u) {
    std::memcpy(directSlotBase_ + recordTableOffset, storage_->wireRecords.data(), recordBytes);
  }
  if (handleBytes != 0u) {
    std::memcpy(directSlotBase_ + handleTableOffset, storage_->wireHandles.data(), handleBytes);
  }
  out.header = header;
  if (!producerIdentity(out.producerIdentity)) return false;
  out.wire = std::span<const std::byte>(directSlotBase_, totalBytes);
  out.wireBytes = totalBytes;
  return out.valid();
}

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues>
inline bool PeSemanticBatchOwner<MaxRecords, MaxPins, MaxSemanticBytes, MaxRects,
                                 MaxSparseValues>::emitExactFixed(std::span<std::byte> destination,
                                                                  PeSemanticExactFixedEmission& out)
    const noexcept {
  out = {};
  EmissionPlan plan{};
  if (!buildEmissionPlan(plan)) return false;
  return emitExactFixedCore(plan, destination, out);
}

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues>
inline bool PeSemanticBatchOwner<MaxRecords, MaxPins, MaxSemanticBytes, MaxRects,
                                 MaxSparseValues>::emitExactFixed(PeSemanticExactFixedEmission& out)
    const noexcept {
  std::byte* const wireBuf = storage_->ensureWire();
  if (!wireBuf) return false;
  return emitExactFixed(std::span<std::byte>(wireBuf, Storage::maxWireBytes), out);
}

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues>
inline bool PeSemanticBatchOwner<MaxRecords, MaxPins, MaxSemanticBytes, MaxRects, MaxSparseValues>::
    emitExactFixedCore(const EmissionPlan& plan, std::span<std::byte> destination,
                       PeSemanticExactFixedEmission& out) const noexcept {
  if (destination.size() < plan.wireBytes || reinterpret_cast<std::uintptr_t>(destination.data()) %
                                                     alignof(D9CCommandChunkWireHandleEntry) !=
                                                 0u) {
    return false;
  }
  std::memcpy(destination.data(), &plan.header, sizeof(plan.header));
  auto records = destination.subspan(plan.header.recordTableOffset, plan.recordBytes());
  auto handles = destination.subspan(plan.header.handleTableOffset, plan.handleBytes());
  auto payload = destination.subspan(plan.header.payloadArenaOffset, plan.payloadBytes);
  const auto zeroGap = [&](std::size_t begin, std::size_t end) noexcept {
    if (begin > end || end > plan.wireBytes) return false;
    std::fill(destination.begin() + begin, destination.begin() + end, std::byte{0});
    return true;
  };
  if (!zeroGap(sizeof(plan.header), plan.header.recordTableOffset) ||
      !zeroGap(plan.header.recordTableOffset + plan.recordBytes(), plan.header.handleTableOffset) ||
      !zeroGap(plan.header.handleTableOffset + plan.handleBytes(),
               plan.header.payloadArenaOffset)) {
    return false;
  }
  if (!copyCanonicalRoles(plan, records, handles, payload)) {
    return false;
  }
  out.header = plan.header;
  if (!producerIdentity(out.producerIdentity)) return false;
  out.wire = std::span<const std::byte>(destination.data(), plan.wireBytes);
  out.wireBytes = plan.wireBytes;
  return out.valid();
}

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues>
inline bool PeSemanticBatchOwner<MaxRecords, MaxPins, MaxSemanticBytes, MaxRects,
                                 MaxSparseValues>::buildEmissionPlan(EmissionPlan& out)
    const noexcept {
  out = {};
  if (!ready_ || recordCount_ == 0u || recordCount_ > MaxRecords) return false;
  // The semantic walk and payload serializer run at admission. At seal we
  // only validate the already materialized role headers and derive the final
  // outer layout, whose offsets depend on the final aggregate counts.
  for (std::size_t i = 0u; i < recordCount_; ++i) {
    const auto& record = storage_->wireRecords[i];
    if (!recordRule(record.type) || record.payloadOffset > emissionPayloadBytes_ ||
        record.payloadSize > emissionPayloadBytes_ - record.payloadOffset ||
        record.firstHandle > emissionHandleCount_ ||
        record.handleCount > emissionHandleCount_ - record.firstHandle) {
      return false;
    }
  }
  out.recordCount = recordCount_;
  out.handleCount = emissionHandleCount_;
  out.payloadBytes = emissionPayloadBytes_;
  if (!fitsStagedWire(out.handleCount, out.payloadBytes)) return false;
  if (out.recordCount > std::numeric_limits<std::uint32_t>::max() ||
      out.handleCount > std::numeric_limits<std::uint32_t>::max() ||
      out.payloadBytes > std::numeric_limits<std::uint32_t>::max())
    return false;
  const auto layout = planExactCommandChunkLayout(static_cast<std::uint32_t>(out.recordCount),
                                                  static_cast<std::uint32_t>(out.handleCount),
                                                  static_cast<std::uint32_t>(out.payloadBytes));
  if (!layout.valid()) return false;
  out.header = {
      .version = D9C_COMMAND_CHUNK_WIRE_VERSION,
      .headerSize = D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE,
      .recordHeaderSize = D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE,
      .handleEntrySize = D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE,
      .recordTableOffset = layout.recordTableOffset,
      .recordCount = layout.recordCount,
      .handleTableOffset = layout.handleTableOffset,
      .handleCount = layout.handleCount,
      .payloadArenaOffset = layout.payloadArenaOffset,
      .payloadArenaSize = layout.payloadBytes,
      .reserved0 = 0u,
      .reserved1 = 0u,
  };
  if (layout.totalBytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES) return false;
  out.wireBytes = layout.totalBytes;
  return true;
}

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues>
template <typename Prepared>
inline bool PeSemanticBatchOwner<MaxRecords, MaxPins, MaxSemanticBytes, MaxRects,
                                 MaxSparseValues>::directHandle(std::uint32_t kind,
                                                                std::uint32_t pin,
                                                                const Prepared& prepared,
                                                                std::size_t globalFirst,
                                                                std::uint32_t& out) const noexcept {
  std::uint32_t local = kPeSemanticNoSlot;
  if (!prepared.identityWitness.findWire(kind, pin, local) ||
      globalFirst + local > std::numeric_limits<std::uint32_t>::max()) {
    return false;
  }
  out = static_cast<std::uint32_t>(globalFirst + local);
  return true;
}

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues>
template <PeSemanticRecordInputLike Input, typename Prepared>
inline bool PeSemanticBatchOwner<MaxRecords, MaxPins, MaxSemanticBytes, MaxRects, MaxSparseValues>::
    writeSparsePayload(const Input& input, const PeSemanticRecordSlot& slot,
                       std::span<std::byte> payload, std::size_t globalFirst,
                       const Prepared& prepared) const noexcept {
  const auto& sparse = peSemanticSparse(input);
  const auto& layout = prepared.sparseLayout;
  const auto count = static_cast<std::size_t>(layout.sectionCount);
  if (!layout.valid || count > D9C_COMMAND_CHUNK_SECTION_COUNT ||
      layout.payloadBytes != payload.size())
    return false;
  D9CCommandChunkWireDrawHeader draw = slot.draw;
  draw.sectionCount = static_cast<std::uint32_t>(count);
  draw.sectionTableOffset = sizeof(draw);
  draw.sectionPayloadOffset =
      static_cast<std::uint32_t>(sizeof(draw) + count * sizeof(D9CCommandChunkWireSectionDesc));
  draw.reserved0 = 0u;
  std::size_t cursor = 0u;
  if (!writeValue(payload, cursor, draw)) return false;
  const auto tableBytes = count * sizeof(D9CCommandChunkWireSectionDesc);
  if (cursor > payload.size() || tableBytes > payload.size() - cursor) return false;
  cursor += tableBytes;
  std::size_t sectionIndex = 0u;
  // Consume the prepared descriptor verbatim.  The only source checks left
  // here are occurrence/byte-span checks and the qualified handle remap;
  // section order, alignment, offsets, and descriptor extent are facts of
  // admission and are never reconstructed by this writer.
  const auto consume = [&](std::uint16_t kind, std::size_t rows, std::size_t bytes,
                           std::uint16_t elementSize, auto&& emit) noexcept {
    if (rows == 0u) return true;
    if (sectionIndex >= count || rows > std::numeric_limits<std::uint32_t>::max() ||
        bytes > std::numeric_limits<std::uint32_t>::max())
      return false;
    const auto& expected = layout.sections[sectionIndex];
    if (expected.kind != kind || expected.count != rows ||
        (elementSize != 0u && expected.elementSize != elementSize) || expected.byteSize != bytes ||
        expected.payloadOffset < cursor || expected.payloadOffset > payload.size() ||
        expected.byteSize > payload.size() - expected.payloadOffset ||
        !zeroPaddingTo(payload, cursor, expected.payloadOffset))
      return false;
    auto destination = payload.subspan(expected.payloadOffset, expected.byteSize);
    if (!emit(destination)) return false;
    cursor = expected.payloadOffset + expected.byteSize;
    const auto descriptorOffset = static_cast<std::size_t>(draw.sectionTableOffset) +
                                  sectionIndex * sizeof(D9CCommandChunkWireSectionDesc);
    if (descriptorOffset > payload.size() ||
        sizeof(D9CCommandChunkWireSectionDesc) > payload.size() - descriptorOffset)
      return false;
    std::memcpy(payload.data() + descriptorOffset, &expected, sizeof(expected));
    ++sectionIndex;
    return true;
  };
  const auto typed = [&](auto kind, const auto& values) noexcept {
    return values.empty() ||
           consume(kind, values.size(), values.size_bytes(),
                   static_cast<std::uint16_t>(sizeof(values[0])),
                   [&](std::span<std::byte> destination) noexcept {
                     std::memcpy(destination.data(), values.data(), values.size_bytes());
                     return true;
                   });
  };
  const auto binding = [&](auto kind, const auto& values, const auto& locators) noexcept {
    using Wire = std::remove_cvref_t<decltype(values[0].wire)>;
    if (values.empty()) return true;
    return consume(
        kind, values.size(), values.size() * sizeof(Wire), static_cast<std::uint16_t>(sizeof(Wire)),
        [&](std::span<std::byte> destination) noexcept {
          if (locators.size() != values.size()) return false;
          for (std::size_t occurrence = 0u; occurrence < values.size(); ++occurrence) {
            const auto& source = values[occurrence];
            const auto& locator = locators[occurrence];
            if (locator.occurrence != occurrence || locator.wireValid != source.wire.valid ||
                (locator.wireValid && locator.hasPin != (source.object.object != nullptr)))
              return false;
            auto value = source.wire;
            if constexpr (requires(Wire wire) { wire.reserved0; }) value.reserved0 = 0u;
            value.handleIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
            if (value.valid && locator.hasPin) {
              if (locator.mappingOrdinal >= prepared.identityWitness.count ||
                  !std::remove_cvref_t<decltype(prepared.identityWitness)>::sameIdentity(
                      prepared.identityWitness.entries[locator.mappingOrdinal].identity,
                      source.object.identity) ||
                  prepared.identityWitness.entries[locator.mappingOrdinal].object !=
                      source.object.object)
                return false;
              const auto& mapping = prepared.identityWitness.entries[locator.mappingOrdinal];
              const auto local = mapping.wireIndex;
              if (local == kPeSemanticNoSlot || local >= prepared.identityWitness.wireCount ||
                  globalFirst + local > std::numeric_limits<std::uint32_t>::max())
                return false;
              value.handleIndex = static_cast<std::uint32_t>(globalFirst + local);
            }
            std::memcpy(destination.data() + occurrence * sizeof(Wire), &value, sizeof(Wire));
          }
          return true;
        });
  };
  const auto constant = [&](auto kind, const auto& range, const auto& source) noexcept {
    return range.registerCount == 0u ||
           consume(kind, range.registerCount, sizeof(range) + source.size(), 0u,
                   [&](std::span<std::byte> destination) noexcept {
                     if (destination.size() < sizeof(range) ||
                         source.size() != destination.size() - sizeof(range))
                       return false;
                     std::memcpy(destination.data(), &range, sizeof(range));
                     if (!source.empty())
                       std::memcpy(destination.data() + sizeof(range), source.data(),
                                   source.size());
                     return true;
                   });
  };
  const auto raw = [&](auto kind, const auto& bytes) noexcept {
    return bytes.empty() ||
           consume(kind, bytes.size(), bytes.size(), static_cast<std::uint16_t>(sizeof(std::byte)),
                   [&](std::span<std::byte> destination) noexcept {
                     std::memcpy(destination.data(), bytes.data(), bytes.size());
                     return true;
                   });
  };
  if (!typed(D9C_COMMAND_CHUNK_SECTION_RENDER_STATE, sparse.renderStates) ||
      !binding(D9C_COMMAND_CHUNK_SECTION_TEXTURE, sparse.textures,
               std::span<const PeSemanticBindingLocator>(
                   prepared.bindingOccurrences.values.data() +
                       prepared.bindingOccurrences.ranges[0].offset,
                   prepared.bindingOccurrences.ranges[0].count)) ||
      !binding(D9C_COMMAND_CHUNK_SECTION_STREAM, sparse.streams,
               std::span<const PeSemanticBindingLocator>(
                   prepared.bindingOccurrences.values.data() +
                       prepared.bindingOccurrences.ranges[1].offset,
                   prepared.bindingOccurrences.ranges[1].count)) ||
      !binding(D9C_COMMAND_CHUNK_SECTION_SHADER, sparse.shaders,
               std::span<const PeSemanticBindingLocator>(
                   prepared.bindingOccurrences.values.data() +
                       prepared.bindingOccurrences.ranges[2].offset,
                   prepared.bindingOccurrences.ranges[2].count)) ||
      !binding(D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT, sparse.vertexInputs,
               std::span<const PeSemanticBindingLocator>(
                   prepared.bindingOccurrences.values.data() +
                       prepared.bindingOccurrences.ranges[3].offset,
                   prepared.bindingOccurrences.ranges[3].count)) ||
      !binding(D9C_COMMAND_CHUNK_SECTION_INDEX_BUFFER, sparse.indexBuffers,
               std::span<const PeSemanticBindingLocator>(
                   prepared.bindingOccurrences.values.data() +
                       prepared.bindingOccurrences.ranges[4].offset,
                   prepared.bindingOccurrences.ranges[4].count)) ||
      !binding(D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET, sparse.renderTargets,
               std::span<const PeSemanticBindingLocator>(
                   prepared.bindingOccurrences.values.data() +
                       prepared.bindingOccurrences.ranges[5].offset,
                   prepared.bindingOccurrences.ranges[5].count)) ||
      !binding(D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL, sparse.depthStencils,
               std::span<const PeSemanticBindingLocator>(
                   prepared.bindingOccurrences.values.data() +
                       prepared.bindingOccurrences.ranges[6].offset,
                   prepared.bindingOccurrences.ranges[6].count)) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_VIEWPORT, sparse.viewports) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_SCISSOR, sparse.scissors) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_MATERIAL, sparse.materials) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_CLIP_PLANE, sparse.clipPlanes) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_TEXTURE_STAGE_STATE, sparse.textureStageStates) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_SAMPLER_STATE, sparse.samplerStates) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_TRANSFORM, sparse.transforms) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_LIGHT, sparse.lights) ||
      !typed(D9C_COMMAND_CHUNK_SECTION_LIGHT_ENABLE, sparse.lightEnables) ||
      !constant(D9C_COMMAND_CHUNK_SECTION_VS_CONST_F, slot.vsFloatConstant,
                sparse.vsFloatConstants.registerBytes) ||
      !constant(D9C_COMMAND_CHUNK_SECTION_VS_CONST_I, slot.vsIntConstant,
                sparse.vsIntConstants.registerBytes) ||
      !constant(D9C_COMMAND_CHUNK_SECTION_VS_CONST_B, slot.vsBoolConstant,
                sparse.vsBoolConstants.registerBytes) ||
      !constant(D9C_COMMAND_CHUNK_SECTION_PS_CONST_F, slot.psFloatConstant,
                sparse.psFloatConstants.registerBytes) ||
      !constant(D9C_COMMAND_CHUNK_SECTION_PS_CONST_I, slot.psIntConstant,
                sparse.psIntConstants.registerBytes) ||
      !constant(D9C_COMMAND_CHUNK_SECTION_PS_CONST_B, slot.psBoolConstant,
                sparse.psBoolConstants.registerBytes) ||
      !raw(D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA, sparse.upIndexData) ||
      !raw(D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA, sparse.upVertexData))
    return false;
  return sectionIndex == count && cursor == payload.size();
}

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues>
template <typename Prepared>
inline bool PeSemanticBatchOwner<MaxRecords, MaxPins, MaxSemanticBytes, MaxRects, MaxSparseValues>::
    writeSparsePlanPayloadQualified(const PeSemanticSparsePlanRecordStaging& slot,
                                    std::span<std::byte> payload, std::size_t globalFirst,
                                    const Prepared& prepared,
                                    const SparseStatePlan::QualifiedSources& sources) noexcept {
  (void)slot;
  const auto& sourceFacts = sources.source;
  const auto& destinationFacts = sources.destination;
  const auto& layout = prepared.sparseLayout;
  const auto count = static_cast<std::size_t>(layout.sectionCount);
  if (!layout.valid || count > D9C_COMMAND_CHUNK_SECTION_COUNT ||
      layout.payloadBytes != payload.size())
    return false;
  auto draw = sparseStatePlanDrawHeader(sourceFacts);
  draw.sectionCount = static_cast<std::uint32_t>(count);
  draw.sectionTableOffset = sizeof(draw);
  draw.sectionPayloadOffset =
      static_cast<std::uint32_t>(sizeof(draw) + count * sizeof(D9CCommandChunkWireSectionDesc));
  draw.reserved0 = 0u;
  std::size_t cursor = 0u;
  if (!writeValue(payload, cursor, draw)) return false;
  const auto tableBytes = count * sizeof(D9CCommandChunkWireSectionDesc);
  if (cursor > payload.size() || tableBytes > payload.size() - cursor) return false;
  cursor += tableBytes;
  std::size_t sectionIndex = 0u;
  const auto consume = [&](std::uint16_t kind, std::size_t rows, std::size_t bytes,
                           std::uint16_t elementSize, auto&& emit) noexcept {
    if (rows == 0u) return true;
    if (sectionIndex >= count || rows > std::numeric_limits<std::uint32_t>::max() ||
        bytes > std::numeric_limits<std::uint32_t>::max())
      return false;
    const auto& expected = layout.sections[sectionIndex];
    if (expected.kind != kind || expected.count != rows ||
        (elementSize != 0u && expected.elementSize != elementSize) || expected.byteSize != bytes ||
        expected.payloadOffset < cursor || expected.payloadOffset > payload.size() ||
        expected.byteSize > payload.size() - expected.payloadOffset ||
        !zeroPaddingTo(payload, cursor, expected.payloadOffset))
      return false;
    auto destination = payload.subspan(expected.payloadOffset, expected.byteSize);
    if (!emit(destination)) return false;
    cursor = expected.payloadOffset + expected.byteSize;
    const auto descriptorOffset = static_cast<std::size_t>(draw.sectionTableOffset) +
                                  sectionIndex * sizeof(D9CCommandChunkWireSectionDesc);
    if (descriptorOffset > payload.size() ||
        sizeof(D9CCommandChunkWireSectionDesc) > payload.size() - descriptorOffset)
      return false;
    std::memcpy(payload.data() + descriptorOffset, &expected, sizeof(expected));
    ++sectionIndex;
    return true;
  };
  const auto visited = [&]<typename Wire>(std::uint16_t kind, std::size_t rows,
                                          auto&& visit) noexcept {
    return rows == 0u ||
           consume(kind, rows, rows * sizeof(Wire), static_cast<std::uint16_t>(sizeof(Wire)),
                   [&](std::span<std::byte> destination) noexcept {
                     std::size_t occurrence = 0u;
                     const auto emit = [&](const Wire& value) noexcept {
                       if (occurrence >= rows) return false;
                       std::memcpy(destination.data() + occurrence * sizeof(Wire), &value,
                                   sizeof(Wire));
                       ++occurrence;
                       return true;
                     };
                     return visit(emit) && occurrence == rows;
                   });
  };
  const auto binding = [&]<typename Wire>(std::uint16_t kind, std::size_t rows, std::size_t family,
                                          auto&& visit) noexcept {
    return rows == 0u ||
           consume(
               kind, rows, rows * sizeof(Wire), static_cast<std::uint16_t>(sizeof(Wire)),
               [&](std::span<std::byte> destination) noexcept {
                 if (family >= prepared.bindingOccurrences.ranges.size() ||
                     prepared.bindingOccurrences.count > prepared.bindingOccurrences.values.size())
                   return false;
                 const auto& range = prepared.bindingOccurrences.ranges[family];
                 if (range.count != rows || range.offset > prepared.bindingOccurrences.count ||
                     range.count > prepared.bindingOccurrences.count - range.offset)
                   return false;
                 std::size_t occurrence = 0u;
                 const auto acquire =
                     [&]<typename Object, typename Identity, typename PinArray, typename Retain>(
                         const PeWireObjectRef& source, const PeSemanticBindingLocator& locator,
                         PinArray& pins, std::size_t& pinCount, Retain retain,
                         std::uint32_t& wireIndex) noexcept {
                       QualifiedBinding<Object, Identity> binding;
                       if (!makeQualifiedBinding<Object, Identity>(source, locator, prepared,
                                                                   globalFirst, binding))
                         return false;
                       return pinPreparedQualifiedBinding<Object, Identity>(
                           pins, pinCount, wireIndex, binding, retain);
                     };
                 const auto emit = [&](Wire value, const PeWireObjectRef& ref) noexcept {
                   if (occurrence >= rows) return false;
                   const auto& locator =
                       prepared.bindingOccurrences.values[range.offset + occurrence];
                   if (locator.occurrence != occurrence || !locator.wireValid ||
                       locator.hasPin != (ref.object != nullptr))
                     return false;
                   if constexpr (requires(Wire wire) { wire.reserved0; }) value.reserved0 = 0u;
                   value.handleIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
                   if (locator.hasPin) {
                     bool acquired = false;
                     std::uint32_t wireIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
                     if constexpr (std::is_same_v<Wire, D9CCommandChunkWireTextureBinding>) {
                       acquired =
                           acquire.template operator()<D9CTexture, PeSemanticTextureIdentity>(
                               ref, locator, storage_->textures, textureCount_, retainTextureFn(),
                               wireIndex);
                     } else if constexpr (std::is_same_v<Wire, D9CCommandChunkWireStreamBinding> ||
                                          std::is_same_v<Wire, D9CCommandChunkWireIndexBinding>) {
                       acquired = acquire.template operator()<D9CBuffer, PeSemanticBufferIdentity>(
                           ref, locator, storage_->buffers, bufferCount_, retainBufferFn(),
                           wireIndex);
                     } else if constexpr (std::is_same_v<Wire, D9CCommandChunkWireShaderBinding>) {
                       acquired = acquire.template operator()<D9CShader, PeSemanticShaderIdentity>(
                           ref, locator, storage_->shaders, shaderCount_, retainShaderFn(),
                           wireIndex);
                     } else if constexpr (std::is_same_v<Wire, D9CCommandChunkWireVertexInput>) {
                       acquired =
                           acquire
                               .template operator()<D9CVertexDecl, PeSemanticDeclarationIdentity>(
                                   ref, locator, storage_->declarations, declarationCount_,
                                   retainDeclarationFn(), wireIndex);
                     } else {
                       acquired =
                           acquire.template operator()<D9CSurface, PeSemanticSurfaceIdentity>(
                               ref, locator, storage_->surfaces, surfaceCount_, retainSurfaceFn(),
                               wireIndex);
                     }
                     if (!acquired) {
                       if constexpr (std::is_same_v<Wire, D9CCommandChunkWireTextureBinding>)
                         lastAdmissionFailure_ = AdmissionFailure::SparseTextures;
                       else if constexpr (std::is_same_v<Wire, D9CCommandChunkWireStreamBinding>)
                         lastAdmissionFailure_ = AdmissionFailure::SparseStreams;
                       else if constexpr (std::is_same_v<Wire, D9CCommandChunkWireShaderBinding>)
                         lastAdmissionFailure_ = AdmissionFailure::SparseShaders;
                       else if constexpr (std::is_same_v<Wire, D9CCommandChunkWireVertexInput>)
                         lastAdmissionFailure_ = AdmissionFailure::SparseVertexInputs;
                       else if constexpr (std::is_same_v<Wire, D9CCommandChunkWireIndexBinding>)
                         lastAdmissionFailure_ = AdmissionFailure::SparseIndexBuffers;
                       else if constexpr (std::is_same_v<Wire,
                                                         D9CCommandChunkWireRenderTargetBinding>)
                         lastAdmissionFailure_ = AdmissionFailure::SparseRenderTargets;
                       else
                         lastAdmissionFailure_ = AdmissionFailure::SparseDepthStencils;
                       return false;
                     }
                     value.handleIndex = static_cast<std::uint32_t>(globalFirst + wireIndex);
                   }
                   std::memcpy(destination.data() + occurrence * sizeof(Wire), &value,
                               sizeof(Wire));
                   ++occurrence;
                   return true;
                 };
                 return visit(emit) && occurrence == rows;
               });
  };
  const auto constant = [&](std::uint16_t kind, const SparseConstantRangeInput& range) noexcept {
    if (!range.present()) return true;
    const D9CCommandChunkWireConstantRange header{
        .startRegister = range.startRegister,
        .registerCount = range.registerCount,
    };
    return consume(kind, range.registerCount, sizeof(header) + range.registerBytes.size(), 0u,
                   [&](std::span<std::byte> destination) noexcept {
                     if (destination.size() != sizeof(header) + range.registerBytes.size())
                       return false;
                     std::memcpy(destination.data(), &header, sizeof(header));
                     if (!range.registerBytes.empty())
                       std::memcpy(destination.data() + sizeof(header), range.registerBytes.data(),
                                   range.registerBytes.size());
                     return true;
                   });
  };
  const auto raw = [&](std::uint16_t kind, std::span<const std::byte> bytes) noexcept {
    return bytes.empty() || consume(kind, bytes.size(), bytes.size(), sizeof(std::byte),
                                    [&](std::span<std::byte> destination) noexcept {
                                      std::memcpy(destination.data(), bytes.data(), bytes.size());
                                      return true;
                                    });
  };
  bool emitted = true;
  const auto& shadow = sources.shadow;
  const auto& bindings = sources.bindings;
  {
    const auto renderStates = sourceFacts.pendingDelta.pendingRenderStatesTyped();
    const auto tss = sourceFacts.pendingDelta.pendingTssTyped();
    const auto samplers = sourceFacts.pendingDelta.pendingSamplerStatesTyped();
    const auto transforms = sourceFacts.pendingDelta.pendingTransformsTyped();
    if (renderStates.size() != sourceFacts.renderStateCount ||
        tss.size() != sourceFacts.textureStageStateCount ||
        samplers.size() != sourceFacts.samplerStateCount ||
        transforms.size() != sourceFacts.transformCount)
      return false;
    const auto visitRenderStates = [&](const auto& emit) noexcept {
      bool ok = true;
      renderStates.forEach([&](RenderStateSlot state, std::uint32_t value) noexcept {
        ok = ok && emit(D9CCommandChunkWireRenderState{.state = rawSlot(state), .value = value});
      });
      return ok;
    };
    const auto visitTextures = [&](const auto& emit) noexcept {
      return forEachSetBitAscending(
          sourceFacts.textureMask & ((1u << D9C_DRAW_PACKET_MAX_TEXTURES) - 1u),
          [&](std::uint32_t source) noexcept {
            D9CCommandChunkWireTextureBinding value{};
            value.slot = source;
            value.valid = 1u;
            return emit(value, bindings.textures[source]);
          });
    };
    const auto visitStreams = [&](const auto& emit) noexcept {
      return forEachSetBitAscending(
          destinationFacts.streamMask & ((1u << D9C_DRAW_PACKET_MAX_STREAMS) - 1u),
          [&](std::uint32_t source) noexcept {
            D9CCommandChunkWireStreamBinding value{};
            value.slot = source;
            value.valid = 1u;
            value.offset = bindings.streams[source].offset;
            value.stride = bindings.streams[source].stride;
            value.frequency = bindings.streamFrequencies[source];
            return emit(value, bindings.streams[source].buffer);
          });
    };
    const auto visitShaders = [&](const auto& emit) noexcept {
      for (std::uint32_t stage = 0u; stage < 2u; ++stage) {
        if ((sourceFacts.shaderMask & (1u << stage)) == 0u) continue;
        D9CCommandChunkWireShaderBinding value{};
        value.stage = stage;
        value.valid = 1u;
        if (!emit(value, stage == 0u ? static_cast<const PeWireObjectRef&>(bindings.vs)
                                     : static_cast<const PeWireObjectRef&>(bindings.ps)))
          return false;
      }
      return true;
    };
    const auto visitVertexInput = [&](const auto& emit) noexcept {
      if (!sourceFacts.vertexInput) return true;
      D9CCommandChunkWireVertexInput value{};
      value.valid = 1u;
      value.kind = sourceFacts.vertexInputKind;
      value.value = bindings.fvf;
      const PeWireObjectRef ref = value.kind == D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION
                                      ? static_cast<const PeWireObjectRef&>(bindings.vdecl)
                                      : PeWireObjectRef{};
      return emit(value, ref);
    };
    const auto visitIndex = [&](const auto& emit) noexcept {
      if (!destinationFacts.indexBuffer) return true;
      D9CCommandChunkWireIndexBinding value{};
      value.valid = 1u;
      return emit(value, bindings.indexBuffer);
    };
    const auto visitRenderTargets = [&](const auto& emit) noexcept {
      return forEachSetBitAscending(
          sourceFacts.renderTargetMask & ((1u << D9C_DRAW_PACKET_MAX_RENDER_TARGETS) - 1u),
          [&](std::uint32_t source) noexcept {
            D9CCommandChunkWireRenderTargetBinding value{};
            value.slot = source;
            value.valid = 1u;
            return emit(value, bindings.renderTargets[source]);
          });
    };
    const auto visitDepthStencil = [&](const auto& emit) noexcept {
      if (!sourceFacts.depthStencil) return true;
      D9CCommandChunkWireDepthStencilBinding value{};
      value.valid = 1u;
      return emit(value, bindings.depthStencil);
    };
    const auto visitClipPlanes = [&](const auto& emit) noexcept {
      for (std::uint32_t source = 0u; source < 6u; ++source) {
        if ((sourceFacts.clipPlaneMask & (1u << source)) == 0u) continue;
        D9CCommandChunkWireClipPlane value{};
        value.slot = source;
        std::memcpy(value.values, &shadow.clipPlaneShadow()[source * 4u], sizeof(value.values));
        if (!emit(value)) return false;
      }
      return true;
    };
    const auto visitTss = [&](const auto& emit) noexcept {
      bool ok = true;
      tss.forEach(
          [&](TextureStageIndex stage, TextureStageStateType type, std::uint32_t value) noexcept {
            ok = ok && emit(D9CDrawPacketTextureStageState{rawSlot(stage), rawSlot(type), value});
          });
      return ok;
    };
    const auto visitSamplers = [&](const auto& emit) noexcept {
      bool ok = true;
      samplers.forEach(
          [&](SamplerIndex sampler, SamplerStateType type, std::uint32_t value) noexcept {
            ok = ok && emit(D9CDrawPacketSamplerState{rawSlot(sampler), rawSlot(type), value});
          });
      return ok;
    };
    const auto visitTransforms = [&](const auto& emit) noexcept {
      bool ok = true;
      transforms.forEach([&](TransformState state, const D9CMatrix& matrix) noexcept {
        ok = ok && emit(D9CDrawPacketTransform{rawSlot(state), 0u, matrix});
      });
      return ok;
    };
    const auto visitLights = [&](const auto& emit) noexcept {
      for (std::uint32_t source = 0u; source < D9C_DRAW_PACKET_MAX_LIGHTS; ++source) {
        if ((sourceFacts.lightMask & (1u << source)) == 0u) continue;
        if (!emit(D9CCommandChunkWireLight{
                .slot = source, .reserved0 = 0u, .light = shadow.lightShadow()[source]}))
          return false;
      }
      return true;
    };
    const auto visitLightEnables = [&](const auto& emit) noexcept {
      const auto enabled = shadow.pendingLightEnableMask();
      for (std::uint32_t source = 0u; source < D9C_DRAW_PACKET_MAX_LIGHTS; ++source) {
        if ((sourceFacts.lightEnableMask & (1u << source)) == 0u) continue;
        if (!emit(D9CCommandChunkWireLightEnable{.slot = source,
                                                 .enabled = (enabled & (1u << source)) != 0u}))
          return false;
      }
      return true;
    };
    const auto once = [](const auto& value) noexcept {
      return [&value](const auto& emit) noexcept { return emit(value); };
    };
    // Layout preparation publishes the active sections in canonical
    // schema order. Consume exactly that inventory so absent categories
    // do not enter a typed/binding/constant/raw helper at all. The
    // prepared descriptor remains the authority for count/order/offset;
    // each visitor only supplies bytes for the active descriptor.
    for (std::size_t active = 0u; active < count && emitted; ++active) {
      const auto kind = layout.sections[active].kind;
      switch (kind) {
        case D9C_COMMAND_CHUNK_SECTION_RENDER_STATE:
          emitted = visited.template operator()<D9CCommandChunkWireRenderState>(
              kind, sourceFacts.renderStateCount, visitRenderStates);
          break;
        case D9C_COMMAND_CHUNK_SECTION_TEXTURE:
          emitted = binding.template operator()<D9CCommandChunkWireTextureBinding>(
              kind, layout.quotaDeltas[kTextures], 0u, visitTextures);
          break;
        case D9C_COMMAND_CHUNK_SECTION_STREAM:
          emitted = binding.template operator()<D9CCommandChunkWireStreamBinding>(
              kind, layout.quotaDeltas[kStreams], 1u, visitStreams);
          break;
        case D9C_COMMAND_CHUNK_SECTION_SHADER:
          emitted = binding.template operator()<D9CCommandChunkWireShaderBinding>(
              kind, layout.quotaDeltas[kShaders], 2u, visitShaders);
          break;
        case D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT:
          emitted = binding.template operator()<D9CCommandChunkWireVertexInput>(kind, 1u, 3u,
                                                                                visitVertexInput);
          break;
        case D9C_COMMAND_CHUNK_SECTION_INDEX_BUFFER:
          emitted = binding.template operator()<D9CCommandChunkWireIndexBinding>(kind, 1u, 4u,
                                                                                 visitIndex);
          break;
        case D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET:
          emitted = binding.template operator()<D9CCommandChunkWireRenderTargetBinding>(
              kind, layout.quotaDeltas[kRenderTargets], 5u, visitRenderTargets);
          break;
        case D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL:
          emitted = binding.template operator()<D9CCommandChunkWireDepthStencilBinding>(
              kind, 1u, 6u, visitDepthStencil);
          break;
        case D9C_COMMAND_CHUNK_SECTION_VIEWPORT:
          emitted =
              visited.template operator()<D9CViewport>(kind, 1u, once(shadow.viewportShadow()));
          break;
        case D9C_COMMAND_CHUNK_SECTION_SCISSOR:
          emitted = visited.template operator()<D9CRect>(kind, 1u, once(shadow.scissorShadow()));
          break;
        case D9C_COMMAND_CHUNK_SECTION_MATERIAL:
          emitted =
              visited.template operator()<D9CMaterial>(kind, 1u, once(shadow.materialShadow()));
          break;
        case D9C_COMMAND_CHUNK_SECTION_CLIP_PLANE:
          emitted = visited.template operator()<D9CCommandChunkWireClipPlane>(
              kind, layout.quotaDeltas[kClipPlanes], visitClipPlanes);
          break;
        case D9C_COMMAND_CHUNK_SECTION_TEXTURE_STAGE_STATE:
          emitted = visited.template operator()<D9CDrawPacketTextureStageState>(
              kind, sourceFacts.textureStageStateCount, visitTss);
          break;
        case D9C_COMMAND_CHUNK_SECTION_SAMPLER_STATE:
          emitted = visited.template operator()<D9CDrawPacketSamplerState>(
              kind, sourceFacts.samplerStateCount, visitSamplers);
          break;
        case D9C_COMMAND_CHUNK_SECTION_TRANSFORM:
          emitted = visited.template operator()<D9CDrawPacketTransform>(
              kind, sourceFacts.transformCount, visitTransforms);
          break;
        case D9C_COMMAND_CHUNK_SECTION_LIGHT:
          emitted = visited.template operator()<D9CCommandChunkWireLight>(
              kind, layout.quotaDeltas[kLights], visitLights);
          break;
        case D9C_COMMAND_CHUNK_SECTION_LIGHT_ENABLE:
          emitted = visited.template operator()<D9CCommandChunkWireLightEnable>(
              kind, layout.quotaDeltas[kLightEnables], visitLightEnables);
          break;
        case D9C_COMMAND_CHUNK_SECTION_VS_CONST_F:
          emitted = constant(kind, sourceFacts.vsFloatConstants);
          break;
        case D9C_COMMAND_CHUNK_SECTION_VS_CONST_I:
          emitted = constant(kind, sourceFacts.vsIntConstants);
          break;
        case D9C_COMMAND_CHUNK_SECTION_VS_CONST_B:
          emitted = constant(kind, sourceFacts.vsBoolConstants);
          break;
        case D9C_COMMAND_CHUNK_SECTION_PS_CONST_F:
          emitted = constant(kind, sourceFacts.psFloatConstants);
          break;
        case D9C_COMMAND_CHUNK_SECTION_PS_CONST_I:
          emitted = constant(kind, sourceFacts.psIntConstants);
          break;
        case D9C_COMMAND_CHUNK_SECTION_PS_CONST_B:
          emitted = constant(kind, sourceFacts.psBoolConstants);
          break;
        case D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA:
          emitted = raw(kind, sourceFacts.payloads.upIndex);
          break;
        case D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA:
          emitted = raw(kind, sourceFacts.payloads.upVertex);
          break;
        default:
          emitted = false;
          break;
      }
    }
  }
  return emitted && sectionIndex == count && cursor == payload.size();
}

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues>
template <typename Prepared>
inline bool PeSemanticBatchOwner<MaxRecords, MaxPins, MaxSemanticBytes, MaxRects, MaxSparseValues>::
    writeSparsePlanPayload(const PeSemanticSparsePlanRecordInput& input,
                           const PeSemanticSparsePlanRecordStaging& slot,
                           std::span<std::byte> payload, std::size_t globalFirst,
                           const Prepared& prepared) noexcept {
  if (input.access == nullptr || input.sparsePlan == nullptr) return false;
  bool written = false;
  const bool qualified = input.sparsePlan->withQualifiedSources(
      *input.access, [&](const SparseStatePlan::QualifiedSources& sources) noexcept {
        if (!sources.destination.chunkContextFinalized ||
            sources.source.draw.recordType != input.recordType)
          return;
        written = writeSparsePlanPayloadQualified(slot, payload, globalFirst, prepared, sources);
      });
  return qualified && written;
}

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues>
template <typename Slot>
inline bool PeSemanticBatchOwner<MaxRecords, MaxPins, MaxSemanticBytes, MaxRects, MaxSparseValues>::
    writeConstantPayload(std::span<const std::byte> source, const Slot& slot,
                         std::span<std::byte> payload) const noexcept {
  std::size_t cursor = 0u;
  if (!writeValue(payload, cursor, slot.setConst) || cursor > payload.size() ||
      source.size() > payload.size() - cursor) {
    return false;
  }
  if (!source.empty()) {
    std::memcpy(payload.data() + cursor, source.data(), source.size());
  }
  cursor += source.size();
  return cursor == payload.size();
}

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues>
template <PeSemanticRecordInputLike Input, typename Prepared>
inline DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR bool
PeSemanticBatchOwner<MaxRecords, MaxPins, MaxSemanticBytes, MaxRects,
                     MaxSparseValues>::writeRecordPayload(const Input& input,
                                                          const PeSemanticRecordSlot& slot,
                                                          std::span<std::byte> payload,
                                                          std::size_t globalFirst,
                                                          const Prepared& prepared) const noexcept {
  const auto& staged = stagedPeSemanticInput(input);
  std::size_t cursor = 0u;
  switch (slot.producer) {
    case PeSemanticProducerKind::DrawPrimitive:
    case PeSemanticProducerKind::DrawIndexedPrimitive:
    case PeSemanticProducerKind::DrawPrimitiveUp:
    case PeSemanticProducerKind::DrawIndexedPrimitiveUp:
    case PeSemanticProducerKind::ApplyState:
      return writeSparsePayload(input, slot, payload, globalFirst, prepared);
    case PeSemanticProducerKind::VsFloatConstant:
    case PeSemanticProducerKind::VsIntConstant:
    case PeSemanticProducerKind::VsBoolConstant:
    case PeSemanticProducerKind::PsFloatConstant:
    case PeSemanticProducerKind::PsIntConstant:
    case PeSemanticProducerKind::PsBoolConstant:
      return writeConstantPayload(staged.constantBytes, slot, payload);
    case PeSemanticProducerKind::Clear: {
      auto fixed = slot.clear;
      fixed.rectCount = slot.clearRects.count;
      fixed.rectOffset = sizeof(fixed);
      if (!writeValue(payload, cursor, fixed) || slot.clearRects.offset > MaxRects ||
          slot.clearRects.count > MaxRects - slot.clearRects.offset ||
          staged.clearRects.size() != slot.clearRects.count ||
          slot.clearRects.count * sizeof(D9CRect) > payload.size() - cursor)
        return false;
      std::memcpy(payload.data() + cursor, staged.clearRects.data(),
                  slot.clearRects.count * sizeof(D9CRect));
      cursor += slot.clearRects.count * sizeof(D9CRect);
      return cursor == payload.size();
    }
    case PeSemanticProducerKind::Present: {
      auto fixed = slot.present;
      fixed.sourceHandleIndex = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
      if (!directHandle(D9C_CHUNK_HANDLE_KIND_SURFACE, slot.surface0, prepared, globalFirst,
                        fixed.sourceHandleIndex) ||
          !writeValue(payload, cursor, fixed))
        return false;
      return cursor == payload.size();
    }
    case PeSemanticProducerKind::StretchRect: {
      auto fixed = slot.stretchRect;
      fixed.reserved0 = 0u;
      if (!directHandle(D9C_CHUNK_HANDLE_KIND_SURFACE, slot.surface0, prepared, globalFirst,
                        fixed.srcHandleIndex) ||
          !directHandle(D9C_CHUNK_HANDLE_KIND_SURFACE, slot.surface1, prepared, globalFirst,
                        fixed.dstHandleIndex) ||
          !writeValue(payload, cursor, fixed))
        return false;
      return cursor == payload.size();
    }
    case PeSemanticProducerKind::ColorFill: {
      auto fixed = slot.colorFill;
      fixed.reserved0 = 0u;
      if (!directHandle(D9C_CHUNK_HANDLE_KIND_SURFACE, slot.surface0, prepared, globalFirst,
                        fixed.surfaceHandleIndex) ||
          !writeValue(payload, cursor, fixed))
        return false;
      return cursor == payload.size();
    }
    case PeSemanticProducerKind::UpdateTexture: {
      D9CCommandChunkWireUpdateTexture fixed{};
      if (!directHandle(D9C_CHUNK_HANDLE_KIND_TEXTURE, slot.texture0, prepared, globalFirst,
                        fixed.srcHandleIndex) ||
          !directHandle(D9C_CHUNK_HANDLE_KIND_TEXTURE, slot.texture1, prepared, globalFirst,
                        fixed.dstHandleIndex) ||
          !writeValue(payload, cursor, fixed))
        return false;
      return cursor == payload.size();
    }
    case PeSemanticProducerKind::UpdateSurface: {
      auto fixed = slot.updateSurface;
      if (!directHandle(D9C_CHUNK_HANDLE_KIND_SURFACE, slot.surface0, prepared, globalFirst,
                        fixed.srcHandleIndex) ||
          !directHandle(D9C_CHUNK_HANDLE_KIND_SURFACE, slot.surface1, prepared, globalFirst,
                        fixed.dstHandleIndex) ||
          !writeValue(payload, cursor, fixed))
        return false;
      return cursor == payload.size();
    }
    case PeSemanticProducerKind::QueryIssue: {
      auto fixed = slot.queryIssue;
      if (!directHandle(D9C_CHUNK_HANDLE_KIND_QUERY, slot.query, prepared, globalFirst,
                        fixed.queryHandleIndex) ||
          !writeValue(payload, cursor, fixed))
        return false;
      return cursor == payload.size();
    }
    case PeSemanticProducerKind::Readback: {
      D9CCommandChunkWireReadback fixed{};
      if (!directHandle(D9C_CHUNK_HANDLE_KIND_SURFACE, slot.surface0, prepared, globalFirst,
                        fixed.srcHandleIndex) ||
          !directHandle(D9C_CHUNK_HANDLE_KIND_SURFACE, slot.surface1, prepared, globalFirst,
                        fixed.dstHandleIndex) ||
          !writeValue(payload, cursor, fixed))
        return false;
      return cursor == payload.size();
    }
    case PeSemanticProducerKind::ReszDepthResolve: {
      D9CCommandChunkWireReszDepthResolve fixed{};
      if (!directHandle(D9C_CHUNK_HANDLE_KIND_SURFACE, slot.surface0, prepared, globalFirst,
                        fixed.msaaDepthHandleIndex) ||
          !directHandle(D9C_CHUNK_HANDLE_KIND_TEXTURE, slot.texture0, prepared, globalFirst,
                        fixed.intzDestHandleIndex) ||
          !writeValue(payload, cursor, fixed))
        return false;
      return cursor == payload.size();
    }
    case PeSemanticProducerKind::GenerateMipmaps: {
      D9CCommandChunkWireGenerateMipmaps fixed{};
      if (!directHandle(D9C_CHUNK_HANDLE_KIND_TEXTURE, slot.texture0, prepared, globalFirst,
                        fixed.textureHandleIndex) ||
          !writeValue(payload, cursor, fixed))
        return false;
      return cursor == payload.size();
    }
    case PeSemanticProducerKind::CommitSharedUploadRanges:
    case PeSemanticProducerKind::UploadTextureSubresource:
    case PeSemanticProducerKind::Count:
      return false;
  }
  return false;
}

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues>
template <typename Prepared>
inline DXMT9_PE_EFFECT_RING_PAYLOAD_ATTR bool PeSemanticBatchOwner<
    MaxRecords, MaxPins, MaxSemanticBytes, MaxRects,
    MaxSparseValues>::writeRecordPayload(const PeSemanticSparsePlanRecordInput& input,
                                         const PeSemanticSparsePlanRecordStaging& slot,
                                         std::span<std::byte> payload, std::size_t globalFirst,
                                         const Prepared& prepared) noexcept {
  return writeSparsePlanPayload(input, slot, payload, globalFirst, prepared);
}

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues>
template <typename Input, typename Slot, typename Prepared>
  requires(PeSemanticRecordInputLike<Input> || PeSemanticSparsePlanInputLike<Input>)
inline bool PeSemanticBatchOwner<MaxRecords, MaxPins, MaxSemanticBytes, MaxRects, MaxSparseValues>::
    materializeCanonicalRecord(const Input& input, const Slot& slot, const Prepared& prepared,
                               const PreparedAppendAuthority& authority) noexcept {
  // Generic/control staging can acquire resources before reaching this
  // point. Preserve its pre-write frontier guard, not merely the later
  // post-serializer check. Compact staging has no callbacks before here.
  if constexpr (PeSemanticRecordInputLike<Input>) {
    if (!authority.binds(prepared, *this)) return false;
  }
  if (!prepared.valid() || prepared.plan.handleCount > kMaxRecordHandles ||
      prepared.payloadOffset > Storage::maxWirePayloadBytes ||
      prepared.plan.payloadBytes > Storage::maxWirePayloadBytes - prepared.payloadOffset ||
      prepared.emissionHandleCount > Storage::maxWireHandles ||
      recordCount_ >= Storage::maxWireRecords) {
    return false;
  }
  const auto& handles = prepared.identityWitness;
  if (handles.wireCount != prepared.plan.handleCount || handles.wireCount > kMaxRecordHandles) {
    return false;
  }
  if (!ensureDirectSlotFitsBeforeWrite(recordCount_ + 1u, prepared.nextEmissionHandleCount,
                                       prepared.nextEmissionPayloadBytes)) {
    return false;
  }
  std::byte* const arenaBase = payloadArenaPtr();
  auto payload =
      std::span<std::byte>(arenaBase + prepared.payloadOffset, prepared.plan.payloadBytes);
  // Payload alignment belongs to the canonical payload role and is emitted
  // verbatim by both segmented and ExactFixed paths. Initialize only the
  // real inter-record gap explicitly; writeRecordPayload clears each
  // record-local alignment gap as it advances and overwrites every payload
  // value, so a wholesale per-record fill is unnecessary.
  if (prepared.payloadOffset > prepared.emissionPayloadBytes) {
    std::fill_n(arenaBase + prepared.emissionPayloadBytes,
                prepared.payloadOffset - prepared.emissionPayloadBytes, std::byte{0});
  }
  if (!writeRecordPayload(input, slot, payload, prepared.emissionHandleCount, prepared)) {
    return false;
  }
  for (std::size_t i = 0u; i < handles.wireCount; ++i) {
    const auto* const entry = handles.wireEntry(i);
    if (entry == nullptr) return false;
    storage_->wireHandles[prepared.emissionHandleCount + i] = {
        .kind = entry->identity.kind,
        .generation = entry->identity.generation,
        .objectId = entry->identity.objectId,
    };
  }
  const auto recordType = peSemanticRecordType(input);
  const auto recordFlags = [&]() noexcept {
    if constexpr (PeSemanticSparsePlanInputLike<Input>)
      return input.recordFlags;
    else
      return stagedPeSemanticInput(input).recordFlags;
  }();
  storage_->wireRecords[recordCount_] = {
      .type = recordType,
      .flags = recordFlags,
      .payloadOffset = static_cast<std::uint32_t>(prepared.payloadOffset),
      .payloadSize = static_cast<std::uint32_t>(prepared.plan.payloadBytes),
      .firstHandle = static_cast<std::uint32_t>(prepared.emissionHandleCount),
      .handleCount = static_cast<std::uint32_t>(handles.wireCount),
      .reserved0 = 0u,
      .reserved1 = 0u,
  };
  if (recordType == D9C_COMMAND_RECORD_PRESENT) {
    hasPresent_ = true;
  } else if (recordType == D9C_COMMAND_RECORD_READBACK) {
    hasReadback_ = true;
  } else if (recordType == D9C_COMMAND_RECORD_QUERY_ISSUE) {
    hasQueryIssue_ = true;
  }
  return true;
}

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues>
template <typename Input, typename Slot, typename Prepared>
  requires(PeSemanticRecordInputLike<Input> || PeSemanticSparsePlanInputLike<Input>)
inline bool PeSemanticBatchOwner<MaxRecords, MaxPins, MaxSemanticBytes, MaxRects, MaxSparseValues>::
    materializePreparedCanonicalRecord(const Input& input, const Slot& slot,
                                       const Prepared& prepared,
                                       const PreparedAppendAuthority& authority) noexcept {
  return materializeCanonicalRecord(input, slot, prepared, authority);
}

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues>
inline bool PeSemanticBatchOwner<MaxRecords, MaxPins, MaxSemanticBytes, MaxRects, MaxSparseValues>::
    materializePreparedCanonicalRecord(const PeSemanticConstantRecordInput& input,
                                       const PeSemanticConstantRecordStaging& slot,
                                       const PeSemanticPreparedConstantRecord& prepared,
                                       const PreparedAppendAuthority& authority) noexcept {
  if (!authority.binds(prepared, *this) || prepared.payloadOffset > Storage::maxWirePayloadBytes ||
      prepared.payloadBytes > Storage::maxWirePayloadBytes - prepared.payloadOffset ||
      prepared.emissionHandleCount > Storage::maxWireHandles ||
      prepared.nextEmissionHandleCount != prepared.emissionHandleCount ||
      recordCount_ >= Storage::maxWireRecords) {
    return false;
  }
  if (!ensureDirectSlotFitsBeforeWrite(recordCount_ + 1u, prepared.nextEmissionHandleCount,
                                       prepared.nextEmissionPayloadBytes)) {
    return false;
  }
  std::byte* const arenaBase = payloadArenaPtr();
  auto payload = std::span<std::byte>(arenaBase + prepared.payloadOffset, prepared.payloadBytes);
  if (prepared.payloadOffset > prepared.emissionPayloadBytes) {
    std::fill_n(arenaBase + prepared.emissionPayloadBytes,
                prepared.payloadOffset - prepared.emissionPayloadBytes, std::byte{0});
  }
  if (!writeConstantPayload(input.constantBytes, slot, payload)) return false;
  storage_->wireRecords[recordCount_] = {
      .type = input.recordType,
      .flags = input.recordFlags,
      .payloadOffset = static_cast<std::uint32_t>(prepared.payloadOffset),
      .payloadSize = static_cast<std::uint32_t>(prepared.payloadBytes),
      .firstHandle = static_cast<std::uint32_t>(prepared.emissionHandleCount),
      .handleCount = 0u,
      .reserved0 = 0u,
      .reserved1 = 0u,
  };
  return true;
}

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues>
inline bool PeSemanticBatchOwner<MaxRecords, MaxPins, MaxSemanticBytes, MaxRects, MaxSparseValues>::
    copyCanonicalRoles(const EmissionPlan& plan, std::span<std::byte> recordRegion,
                       std::span<std::byte> handleRegion,
                       std::span<std::byte> payloadRegion) const noexcept {
  if (recordRegion.size() < plan.recordBytes() || handleRegion.size() < plan.handleBytes() ||
      payloadRegion.size() < plan.payloadBytes ||
      !fitsStagedWire(plan.handleCount, plan.payloadBytes)) {
    return false;
  }
  std::memcpy(recordRegion.data(), storage_->wireRecords.data(), plan.recordBytes());
  std::memcpy(handleRegion.data(), storage_->wireHandles.data(), plan.handleBytes());
  std::memmove(payloadRegion.data(), payloadArenaPtr(), plan.payloadBytes);
  return true;
}

template <std::size_t MaxRecords, std::size_t MaxPins, std::size_t MaxSemanticBytes,
          std::size_t MaxRects, std::size_t MaxSparseValues>
inline std::size_t PeSemanticBatchOwner<MaxRecords, MaxPins, MaxSemanticBytes, MaxRects,
                                        MaxSparseValues>::ownedMaterializedBytes() const noexcept {
  if (!ready_) return 0u;
  std::size_t bytes = recordCount_ * sizeof(storage_->records[0]);
  bytes += surfaceCount_ * sizeof(storage_->surfaces[0]);
  bytes += textureCount_ * sizeof(storage_->textures[0]);
  bytes += bufferCount_ * sizeof(storage_->buffers[0]);
  bytes += shaderCount_ * sizeof(storage_->shaders[0]);
  bytes += declarationCount_ * sizeof(storage_->declarations[0]);
  bytes += queryCount_ * sizeof(storage_->queries[0]);
  bytes += recordCount_ * sizeof(storage_->wireRecords[0]);
  bytes += emissionHandleCount_ * sizeof(storage_->wireHandles[0]);
  bytes += emissionPayloadBytes_;
  return bytes;
}

}  // namespace dxmt9::d3d9::pe
