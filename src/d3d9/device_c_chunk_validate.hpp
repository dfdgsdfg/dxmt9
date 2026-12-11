#pragma once

#include "device_c_chunk_schema.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace dxmt9::d3d9 {

enum class CommandChunkValidationStatus : std::uint8_t {
  Valid,
  MissingHeader,
  OuterVersionMismatch,
  OuterCountMismatch,
  InvalidHeader,
  InvalidSourceIdentity,
  InvalidChunkRange,
  InvalidAlignment,
  NonCanonicalChunkLayout,
  NonZeroReserved,
  InvalidHandleEntry,
  InvalidRecordType,
  InvalidRecordFlags,
  NonCanonicalHandleSlice,
  InvalidPayloadRange,
  InvalidPayloadSize,
  NonCanonicalPayloadLayout,
  InvalidDrawHeader,
  InvalidSectionTable,
  InvalidSectionOrder,
  InvalidSectionSchema,
  InvalidSectionRange,
  NonZeroPadding,
  InvalidHandleReference,
  HandleSliceMismatch,
  InvalidFullSnapshot,
  InvalidConstantRange,
  InvalidUpData,
  ScratchAllocationFailed,
};

struct CommandChunkEnvelope {
  std::uint32_t version = D9C_COMMAND_CHUNK_VERSION;
  std::uint32_t recordCount = 0u;
  std::uint32_t handleCount = 0u;
  D9CCommandChunkProducerIdentity producerIdentity{};
};

struct ImportedSectionView {
  D9CCommandChunkWireSectionDesc descriptor{};
  std::span<const std::byte> payload{};
};

struct ImportedRecordView {
  D9CCommandChunkWireRecordHeader header{};
  std::span<const std::byte> payload{};
  std::span<const D9CCommandChunkWireHandleEntry> handles{};
  D9CCommandChunkWireDrawHeader drawHeader{};
  std::span<const D9CCommandChunkWireSectionDesc> sections{};

  bool sparseState() const noexcept {
    const auto* rule = recordRule(header.type);
    return rule && (rule->ruleFlags & RecordRuleSparseState) != 0u;
  }
  ImportedSectionView section(std::size_t index) const noexcept;
};

struct ImportedChunkView {
  D9CCommandChunkWireHeader header{};
  std::span<const D9CCommandChunkWireRecordHeader> records{};
  std::span<const D9CCommandChunkWireHandleEntry> handles{};
  std::span<const std::byte> payloadArena{};

  bool empty() const noexcept { return records.empty(); }
  ImportedRecordView record(std::size_t index) const noexcept;
};

struct CommandChunkValidationResult {
  CommandChunkValidationStatus status = CommandChunkValidationStatus::MissingHeader;
  std::uint32_t failedRecordIndex = 0xffffffffu;
  std::uint32_t failedSectionIndex = 0xffffffffu;
  std::uint32_t failedHandleIndex = 0xffffffffu;
  std::uint32_t byteOffset = 0u;

  bool valid() const noexcept { return status == CommandChunkValidationStatus::Valid; }
};

struct CommandChunkValidationScratch {
  std::vector<std::uint8_t> referencedHandles;
  bool sharedHandles = false;
};

CommandChunkValidationResult validateCommandChunk(std::span<const std::byte> blob,
                                                  const CommandChunkEnvelope& envelope,
                                                  ImportedChunkView* out,
                                                  CommandChunkValidationScratch& scratch) noexcept;

CommandChunkValidationResult validateCommandChunk(std::span<const std::byte> blob,
                                                  const CommandChunkEnvelope& envelope,
                                                  ImportedChunkView* out = nullptr) noexcept;

CommandChunkValidationResult validatePayloadFirstCommandChunk(std::span<const std::byte> blob,
                                                              const CommandChunkEnvelope& envelope,
                                                              ImportedChunkView* out = nullptr,
                                                              bool sharedHandles = false) noexcept;

// Rebuilds the span-only imported view after verifying disjoint region geometry
// and O(recordCount) record bounds/opcodes. Preserves a safe internal contract
// without re-parsing sparse section bodies on the worker path.
bool importPrevalidatedCommandChunk(std::span<const std::byte> blob,
                                    const CommandChunkEnvelope& envelope,
                                    ImportedChunkView& out) noexcept;

CommandChunkValidationResult validateSegmentedCommandChunk(
    const D9CCommandChunkSegmentedTransportV1& transport, std::span<const std::byte> records,
    std::span<const std::byte> handles, std::span<const std::byte> payload,
    const CommandChunkEnvelope& envelope, ImportedChunkView* out = nullptr) noexcept;

// Validates only the producer identity, transport/header metadata, canonical
// virtual layout, exact role extents, and live role-span geometry. It never
// reads a record, handle, or payload body and performs no scratch allocation.
CommandChunkValidationResult validateSegmentedCommandChunkEnvelope(
    const D9CCommandChunkSegmentedTransportV1& transport, std::span<const std::byte> records,
    std::span<const std::byte> handles, std::span<const std::byte> payload,
    const CommandChunkEnvelope& envelope) noexcept;

// Validates segmented envelope geometry, handle entries, canonical record/handle
// /payload layout, alignment, padding, and fixed records synchronously on
// ingress while deferring sparse draw/apply section-body validation to worker.
CommandChunkValidationResult validateSegmentedChunkIngressHeader(
    const D9CCommandChunkSegmentedTransportV1& transport, std::span<const std::byte> records,
    std::span<const std::byte> handles, std::span<const std::byte> payload,
    const CommandChunkEnvelope& envelope, ImportedChunkView* out = nullptr) noexcept;

CommandChunkValidationResult validateContiguousChunkIngressHeader(
    std::span<const std::byte> blob, const CommandChunkEnvelope& envelope,
    ImportedChunkView* out = nullptr) noexcept;

bool importPrevalidatedSegmentedCommandChunk(const D9CCommandChunkWireHeader& header,
                                             std::span<const std::byte> records,
                                             std::span<const std::byte> handles,
                                             std::span<const std::byte> payload,
                                             const CommandChunkEnvelope& envelope,
                                             ImportedChunkView& out) noexcept;

}  // namespace dxmt9::d3d9
