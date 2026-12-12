#include "device_c_chunk_validate.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <vector>

namespace dxmt9::d3d9 {

namespace {

constexpr std::uint32_t kNoIndex = 0xffffffffu;

bool checkedAdd(std::uint64_t a, std::uint64_t b, std::uint64_t& out) {
  if (a > std::numeric_limits<std::uint64_t>::max() - b) {
    return false;
  }
  out = a + b;
  return true;
}

bool checkedMul(std::uint64_t a, std::uint64_t b, std::uint64_t& out) {
  if (a != 0u && b > std::numeric_limits<std::uint64_t>::max() / a) {
    return false;
  }
  out = a * b;
  return true;
}

bool alignUp(std::uint64_t value, std::uint32_t alignment, std::uint64_t& out) {
  if (alignment == 0u || (alignment & (alignment - 1u)) != 0u) {
    return false;
  }
  const auto mask = static_cast<std::uint64_t>(alignment - 1u);
  if (value > std::numeric_limits<std::uint64_t>::max() - mask) {
    return false;
  }
  out = (value + mask) & ~mask;
  return true;
}

bool rangeValid(std::size_t size, std::uint64_t offset, std::uint64_t bytes) {
  return offset <= size && bytes <= size - offset;
}

bool pointerAligned(const std::byte* base, std::uint64_t offset, std::size_t alignment) {
  if (!base) {
    return false;
  }
  return (reinterpret_cast<std::uintptr_t>(base) + offset) % alignment == 0u;
}

bool zeroBytes(std::span<const std::byte> bytes, std::uint64_t begin, std::uint64_t end) {
  if (begin > end || !rangeValid(bytes.size(), begin, end - begin)) {
    return false;
  }
  if (begin == end) {
    return true;
  }
  const auto* ptr = bytes.data() + begin;
  std::size_t remaining = static_cast<std::size_t>(end - begin);
  while (remaining >= sizeof(std::uint64_t)) {
    std::uint64_t word = 0u;
    std::memcpy(&word, ptr, sizeof(word));
    if (word != 0u) return false;
    ptr += sizeof(std::uint64_t);
    remaining -= sizeof(std::uint64_t);
  }
  while (remaining-- > 0u) {
    if (*ptr++ != std::byte{0}) return false;
  }
  return true;
}

template <typename T>
bool load(std::span<const std::byte> bytes, std::uint64_t offset, T& out) {
  if (!rangeValid(bytes.size(), offset, sizeof(T))) {
    return false;
  }
  std::memcpy(&out, bytes.data() + offset, sizeof(T));
  return true;
}

CommandChunkValidationResult failure(CommandChunkValidationStatus status,
                                     std::uint32_t record = kNoIndex,
                                     std::uint32_t section = kNoIndex,
                                     std::uint32_t handle = kNoIndex,
                                     std::uint32_t byteOffset = 0u) {
  return CommandChunkValidationResult{
      .status = status,
      .failedRecordIndex = record,
      .failedSectionIndex = section,
      .failedHandleIndex = handle,
      .byteOffset = byteOffset,
  };
}

bool isBoolean(std::uint32_t value) {
  return value <= 1u;
}

std::uint32_t constantElementSize(std::uint32_t type) {
  switch (type) {
    case D9C_COMMAND_RECORD_SET_VS_CONST_F:
    case D9C_COMMAND_RECORD_SET_VS_CONST_I:
    case D9C_COMMAND_RECORD_SET_PS_CONST_F:
    case D9C_COMMAND_RECORD_SET_PS_CONST_I:
      return 16u;
    case D9C_COMMAND_RECORD_SET_VS_CONST_B:
    case D9C_COMMAND_RECORD_SET_PS_CONST_B:
      return 4u;
    default:
      return 0u;
  }
}

std::uint32_t constantRegisterLimit(std::uint32_t type) {
  switch (type) {
    case D9C_COMMAND_RECORD_SET_VS_CONST_F:
      return D9C_DRAW_PACKET_MAX_CONST_VS_F;
    case D9C_COMMAND_RECORD_SET_VS_CONST_I:
      return D9C_DRAW_PACKET_MAX_CONST_VS_I;
    case D9C_COMMAND_RECORD_SET_VS_CONST_B:
      return D9C_DRAW_PACKET_MAX_CONST_VS_B;
    case D9C_COMMAND_RECORD_SET_PS_CONST_F:
      return D9C_DRAW_PACKET_MAX_CONST_PS_F;
    case D9C_COMMAND_RECORD_SET_PS_CONST_I:
      return D9C_DRAW_PACKET_MAX_CONST_PS_I;
    case D9C_COMMAND_RECORD_SET_PS_CONST_B:
      return D9C_DRAW_PACKET_MAX_CONST_PS_B;
    default:
      return 0u;
  }
}

std::uint32_t constantSectionLimit(std::uint16_t kind) {
  switch (kind) {
    case D9C_COMMAND_CHUNK_SECTION_VS_CONST_F:
      return D9C_DRAW_PACKET_MAX_CONST_VS_F;
    case D9C_COMMAND_CHUNK_SECTION_VS_CONST_I:
      return D9C_DRAW_PACKET_MAX_CONST_VS_I;
    case D9C_COMMAND_CHUNK_SECTION_VS_CONST_B:
      return D9C_DRAW_PACKET_MAX_CONST_VS_B;
    case D9C_COMMAND_CHUNK_SECTION_PS_CONST_F:
      return D9C_DRAW_PACKET_MAX_CONST_PS_F;
    case D9C_COMMAND_CHUNK_SECTION_PS_CONST_I:
      return D9C_DRAW_PACKET_MAX_CONST_PS_I;
    case D9C_COMMAND_CHUNK_SECTION_PS_CONST_B:
      return D9C_DRAW_PACKET_MAX_CONST_PS_B;
    default:
      return 0u;
  }
}

bool primitiveElementCount(std::uint32_t type, std::uint32_t primitiveCount, std::uint64_t& count) {
  switch (type) {
    case 1u:
      count = primitiveCount;
      return true;
    case 2u:
      return checkedMul(primitiveCount, 2u, count);
    case 3u:
      return checkedAdd(primitiveCount, 1u, count);
    case 4u:
      return checkedMul(primitiveCount, 3u, count);
    case 5u:
    case 6u:
      return checkedAdd(primitiveCount, 2u, count);
    default:
      return false;
  }
}

CommandChunkValidationResult markHandleReference(
    std::uint32_t handleIndex, std::uint32_t expectedKind, bool nullable, std::uint32_t recordIndex,
    const D9CCommandChunkWireRecordHeader& record,
    std::span<const D9CCommandChunkWireHandleEntry> handles, CommandChunkValidationScratch& scratch,
    std::uint32_t byteOffset, std::uint32_t sectionIndex = kNoIndex) {
  if (handleIndex == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) {
    return nullable ? CommandChunkValidationResult{.status = CommandChunkValidationStatus::Valid}
                    : failure(CommandChunkValidationStatus::InvalidHandleReference, recordIndex,
                              sectionIndex, kNoIndex, byteOffset);
  }
  const auto sliceEnd = static_cast<std::uint64_t>(record.firstHandle) + record.handleCount;
  if (handleIndex >= handles.size() ||
      (!scratch.sharedHandles && (handleIndex < record.firstHandle || handleIndex >= sliceEnd))) {
    return failure(CommandChunkValidationStatus::InvalidHandleReference, recordIndex, sectionIndex,
                   handleIndex, byteOffset);
  }
  if (handles[handleIndex].kind != expectedKind) {
    return failure(CommandChunkValidationStatus::InvalidHandleReference, recordIndex, sectionIndex,
                   handleIndex, byteOffset);
  }
  scratch.referencedHandles[handleIndex] = 1u;
  return CommandChunkValidationResult{.status = CommandChunkValidationStatus::Valid};
}

CommandChunkValidationResult validateFixedRecord(
    std::span<const std::byte> payload, std::uint32_t recordIndex,
    const D9CCommandChunkWireRecordHeader& record,
    std::span<const D9CCommandChunkWireHandleEntry> handles,
    CommandChunkValidationScratch& scratch) {
  const auto type = record.type;
  const auto elementSize = constantElementSize(type);
  if (elementSize != 0u) {
    D9CCommandChunkWireSetConst fixed{};
    if (!load(payload, 0u, fixed)) {
      return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
    }
    const auto limit = constantRegisterLimit(type);
    const auto registerEnd = static_cast<std::uint64_t>(fixed.startRegister) + fixed.registerCount;
    std::uint64_t dataBytes = 0u;
    std::uint64_t expected = 0u;
    if (registerEnd > limit || !checkedMul(fixed.registerCount, elementSize, dataBytes) ||
        !checkedAdd(sizeof(fixed), dataBytes, expected) || expected != payload.size()) {
      return failure(CommandChunkValidationStatus::InvalidConstantRange, recordIndex);
    }
    return CommandChunkValidationResult{.status = CommandChunkValidationStatus::Valid};
  }

  switch (type) {
    case D9C_COMMAND_RECORD_CLEAR: {
      D9CCommandChunkWireClear fixed{};
      if (!load(payload, 0u, fixed)) {
        return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
      }
      std::uint64_t rectBytes = 0u;
      std::uint64_t expected = 0u;
      if (fixed.rectOffset != sizeof(fixed) ||
          !checkedMul(fixed.rectCount, sizeof(D9CRect), rectBytes) ||
          !checkedAdd(fixed.rectOffset, rectBytes, expected) || expected != payload.size()) {
        return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
      }
      break;
    }
    case D9C_COMMAND_RECORD_PRESENT: {
      D9CCommandChunkWirePresent fixed{};
      if (payload.size() != sizeof(fixed) || !load(payload, 0u, fixed)) {
        return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
      }
      if (!isBoolean(fixed.hasSrc) || !isBoolean(fixed.hasDst) || record.handleCount > 1u) {
        return failure(CommandChunkValidationStatus::NonZeroReserved, recordIndex);
      }
      if (record.handleCount == 0u) {
        if (fixed.sourceHandleIndex != 0u) {
          return failure(CommandChunkValidationStatus::InvalidHandleReference, recordIndex);
        }
      }
      break;
    }
    case D9C_COMMAND_RECORD_STRETCH_RECT: {
      D9CCommandChunkWireStretchRect fixed{};
      if (payload.size() != sizeof(fixed) || !load(payload, 0u, fixed)) {
        return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
      }
      if (!isBoolean(fixed.hasSrcRect) || !isBoolean(fixed.hasDstRect) || fixed.reserved0 != 0u) {
        return failure(CommandChunkValidationStatus::NonZeroReserved, recordIndex);
      }
      break;
    }
    case D9C_COMMAND_RECORD_COLOR_FILL: {
      D9CCommandChunkWireColorFill fixed{};
      if (payload.size() != sizeof(fixed) || !load(payload, 0u, fixed)) {
        return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
      }
      if (!isBoolean(fixed.hasRect) || fixed.reserved0 != 0u) {
        return failure(CommandChunkValidationStatus::NonZeroReserved, recordIndex);
      }
      break;
    }
    case D9C_COMMAND_RECORD_UPDATE_SURFACE: {
      D9CCommandChunkWireUpdateSurface fixed{};
      if (payload.size() != sizeof(fixed) || !load(payload, 0u, fixed)) {
        return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
      }
      if (!isBoolean(fixed.hasSrcRect) || !isBoolean(fixed.hasDstPoint)) {
        return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
      }
      break;
    }
    case D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES: {
      D9CCommandRecordCommitSharedUploadRanges fixed{};
      if (!load(payload, 0u, fixed) || fixed.rangeCount == 0u || record.handleCount != 0u) {
        return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
      }
      std::uint64_t rangeBytes = 0u;
      std::uint64_t expected = 0u;
      if (!checkedMul(fixed.rangeCount, sizeof(D9CBufferRangeUpload), rangeBytes) ||
          !checkedAdd(sizeof(fixed), rangeBytes, expected) || expected != payload.size()) {
        return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
      }
      break;
    }
    default: {
      const auto* rule = recordRule(type);
      if (!rule || payload.size() != rule->fixedPayloadSize) {
        return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
      }
      break;
    }
  }

  for (const auto& field : kRecordHandleFieldRules) {
    if (field.recordType != type) {
      continue;
    }
    if (type == D9C_COMMAND_RECORD_PRESENT && record.handleCount == 0u) {
      continue;
    }
    std::uint32_t index = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
    if (!load(payload, field.payloadOffset, index)) {
      return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
    }
    const auto result = markHandleReference(index, field.handleKind, field.nullable, recordIndex,
                                            record, handles, scratch, field.payloadOffset);
    if (!result.valid()) {
      return result;
    }
  }
  return CommandChunkValidationResult{.status = CommandChunkValidationStatus::Valid};
}

CommandChunkValidationResult validateSectionElements(
    const D9CCommandChunkWireSectionDesc& desc, std::span<const std::byte> bytes,
    std::uint32_t recordIndex, std::uint32_t sectionIndex,
    const D9CCommandChunkWireRecordHeader& record,
    std::span<const D9CCommandChunkWireHandleEntry> handles,
    CommandChunkValidationScratch& scratch) {
  switch (desc.kind) {
    case D9C_COMMAND_CHUNK_SECTION_RENDER_STATE:
    case D9C_COMMAND_CHUNK_SECTION_VIEWPORT:
    case D9C_COMMAND_CHUNK_SECTION_SCISSOR:
    case D9C_COMMAND_CHUNK_SECTION_MATERIAL:
    case D9C_COMMAND_CHUNK_SECTION_TEXTURE_STAGE_STATE:
    case D9C_COMMAND_CHUNK_SECTION_SAMPLER_STATE:
    case D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA:
    case D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA:
      return CommandChunkValidationResult{.status = CommandChunkValidationStatus::Valid};
    default:
      break;
  }
  const auto* handleRule = sectionHandleFieldRule(desc.kind);
  std::uint32_t previousSlot = 0u;
  std::uint32_t lastSlot = 0u;
  bool havePreviousSlot = false;
  const bool slotOrderedSection = desc.kind == D9C_COMMAND_CHUNK_SECTION_TEXTURE ||
                                  desc.kind == D9C_COMMAND_CHUNK_SECTION_STREAM ||
                                  desc.kind == D9C_COMMAND_CHUNK_SECTION_SHADER ||
                                  desc.kind == D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET ||
                                  desc.kind == D9C_COMMAND_CHUNK_SECTION_CLIP_PLANE ||
                                  desc.kind == D9C_COMMAND_CHUNK_SECTION_LIGHT ||
                                  desc.kind == D9C_COMMAND_CHUNK_SECTION_LIGHT_ENABLE;
  for (std::uint32_t i = 0u; i < desc.count; ++i) {
    const auto elementOffset = static_cast<std::uint64_t>(i) * desc.elementSize;
    if (handleRule) {
      std::uint32_t index = D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX;
      if (!load(bytes, elementOffset + handleRule->payloadOffset, index)) {
        return failure(CommandChunkValidationStatus::InvalidSectionRange, recordIndex,
                       sectionIndex);
      }
      const auto result =
          markHandleReference(index, handleRule->handleKind, handleRule->nullable, recordIndex,
                              record, handles, scratch,
                              static_cast<std::uint32_t>(desc.payloadOffset + elementOffset +
                                                         handleRule->payloadOffset),
                              sectionIndex);
      if (!result.valid()) {
        return result;
      }
    }

    switch (desc.kind) {
      case D9C_COMMAND_CHUNK_SECTION_TEXTURE: {
        D9CCommandChunkWireTextureBinding value{};
        load(bytes, elementOffset, value);
        if (value.slot >= D9C_DRAW_PACKET_MAX_TEXTURES || !isBoolean(value.valid) ||
            value.reserved0 != 0u ||
            (!value.valid && value.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX)) {
          return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                         sectionIndex);
        }
        previousSlot = value.slot;
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_STREAM: {
        D9CCommandChunkWireStreamBinding value{};
        load(bytes, elementOffset, value);
        if (value.slot >= D9C_DRAW_PACKET_MAX_STREAMS || !isBoolean(value.valid) ||
            value.reserved0 != 0u ||
            (!value.valid && value.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX)) {
          return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                         sectionIndex);
        }
        previousSlot = value.slot;
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_SHADER: {
        D9CCommandChunkWireShaderBinding value{};
        load(bytes, elementOffset, value);
        if (value.stage > D9C_COMMAND_CHUNK_SHADER_STAGE_PIXEL || !isBoolean(value.valid) ||
            value.reserved0 != 0u ||
            (!value.valid && value.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX)) {
          return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                         sectionIndex);
        }
        previousSlot = value.stage;
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT: {
        D9CCommandChunkWireVertexInput value{};
        load(bytes, elementOffset, value);
        if (!isBoolean(value.valid) || value.kind > D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION ||
            (!value.valid &&
             (value.value != 0u || value.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX)) ||
            (value.valid && value.kind == D9C_COMMAND_CHUNK_VERTEX_INPUT_FVF &&
             value.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX)) {
          return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                         sectionIndex);
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_INDEX_BUFFER: {
        D9CCommandChunkWireIndexBinding value{};
        load(bytes, elementOffset, value);
        if (!isBoolean(value.valid) ||
            (!value.valid && value.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX)) {
          return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                         sectionIndex);
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET: {
        D9CCommandChunkWireRenderTargetBinding value{};
        load(bytes, elementOffset, value);
        if (value.slot >= D9C_DRAW_PACKET_MAX_RENDER_TARGETS || !isBoolean(value.valid) ||
            value.reserved0 != 0u ||
            (!value.valid && value.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX)) {
          return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                         sectionIndex);
        }
        previousSlot = value.slot;
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL: {
        D9CCommandChunkWireDepthStencilBinding value{};
        load(bytes, elementOffset, value);
        if (!isBoolean(value.valid) ||
            (!value.valid && value.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX)) {
          return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                         sectionIndex);
        }
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_CLIP_PLANE: {
        D9CCommandChunkWireClipPlane value{};
        load(bytes, elementOffset, value);
        if (value.slot >= 6u || value.reserved0 != 0u) {
          return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                         sectionIndex);
        }
        previousSlot = value.slot;
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_LIGHT: {
        D9CCommandChunkWireLight value{};
        load(bytes, elementOffset, value);
        if (value.slot >= D9C_DRAW_PACKET_MAX_LIGHTS || value.reserved0 != 0u) {
          return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                         sectionIndex);
        }
        previousSlot = value.slot;
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_LIGHT_ENABLE: {
        D9CCommandChunkWireLightEnable value{};
        load(bytes, elementOffset, value);
        if (value.slot >= D9C_DRAW_PACKET_MAX_LIGHTS || !isBoolean(value.enabled)) {
          return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                         sectionIndex);
        }
        previousSlot = value.slot;
        break;
      }
      case D9C_COMMAND_CHUNK_SECTION_TRANSFORM: {
        D9CDrawPacketTransform value{};
        load(bytes, elementOffset, value);
        if (value.reserved != 0u) {
          return failure(CommandChunkValidationStatus::NonZeroReserved, recordIndex, sectionIndex);
        }
        break;
      }
      default:
        break;
    }

    if (slotOrderedSection) {
      if (havePreviousSlot && previousSlot <= lastSlot) {
        return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                       sectionIndex);
      }
      lastSlot = previousSlot;
      havePreviousSlot = true;
    }
  }
  return CommandChunkValidationResult{.status = CommandChunkValidationStatus::Valid};
}

CommandChunkValidationResult validateSparseRecord(
    std::span<const std::byte> payload, std::uint32_t recordIndex,
    const D9CCommandChunkWireRecordHeader& record,
    std::span<const D9CCommandChunkWireHandleEntry> handles,
    CommandChunkValidationScratch& scratch) {
  D9CCommandChunkWireDrawHeader draw{};
  if (!load(payload, 0u, draw) || draw.reserved0 != 0u ||
      (draw.flags & ~D9C_COMMAND_CHUNK_DRAW_FLAG_FULL_SNAPSHOT) != 0u) {
    return failure(CommandChunkValidationStatus::InvalidDrawHeader, recordIndex);
  }

  const bool isApply = record.type == D9C_COMMAND_RECORD_APPLY_STATE;
  if (isApply) {
    if (draw.primitiveType != 0u || draw.baseVertex != 0 || draw.minVertex != 0u ||
        draw.numVertices != 0u || draw.startVertex != 0u || draw.startIndex != 0u ||
        draw.primitiveCount != 0u || draw.stride != 0u || draw.indexFormat != 0u) {
      return failure(CommandChunkValidationStatus::InvalidDrawHeader, recordIndex);
    }
  } else {
    std::uint64_t ignored = 0u;
    if (!primitiveElementCount(draw.primitiveType, draw.primitiveCount, ignored)) {
      return failure(CommandChunkValidationStatus::InvalidDrawHeader, recordIndex);
    }
  }

  switch (record.type) {
    case D9C_COMMAND_RECORD_DRAW_PRIMITIVE:
      if (draw.baseVertex != 0 || draw.minVertex != 0u || draw.numVertices != 0u ||
          draw.startIndex != 0u || draw.stride != 0u || draw.indexFormat != 0u) {
        return failure(CommandChunkValidationStatus::InvalidDrawHeader, recordIndex);
      }
      break;
    case D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE:
      if (draw.startVertex != 0u || draw.stride != 0u || draw.indexFormat != 0u) {
        return failure(CommandChunkValidationStatus::InvalidDrawHeader, recordIndex);
      }
      break;
    case D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP:
      if (draw.baseVertex != 0 || draw.minVertex != 0u || draw.numVertices != 0u ||
          draw.startVertex != 0u || draw.startIndex != 0u || draw.stride == 0u ||
          draw.indexFormat != 0u) {
        return failure(CommandChunkValidationStatus::InvalidDrawHeader, recordIndex);
      }
      break;
    case D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP:
      if (draw.baseVertex != 0 || draw.startVertex != 0u || draw.startIndex != 0u ||
          draw.numVertices == 0u || draw.stride == 0u ||
          (draw.indexFormat != 101u && draw.indexFormat != 102u)) {
        return failure(CommandChunkValidationStatus::InvalidDrawHeader, recordIndex);
      }
      break;
    default:
      break;
  }

  if (draw.sectionCount == 0u) {
    if (draw.sectionTableOffset != sizeof(draw) || draw.sectionPayloadOffset != sizeof(draw)) {
      return failure(CommandChunkValidationStatus::InvalidSectionTable, recordIndex);
    }
    if (payload.size() != sizeof(draw)) {
      return failure(CommandChunkValidationStatus::NonCanonicalPayloadLayout, recordIndex);
    }
    if ((draw.flags & D9C_COMMAND_CHUNK_DRAW_FLAG_FULL_SNAPSHOT) != 0u) {
      return failure(CommandChunkValidationStatus::InvalidFullSnapshot, recordIndex);
    }
    if (record.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
        record.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
      return failure(CommandChunkValidationStatus::InvalidUpData, recordIndex);
    }
    return CommandChunkValidationResult{.status = CommandChunkValidationStatus::Valid};
  }

  std::uint64_t tableBytes = 0u;
  std::uint64_t tableEnd = 0u;
  std::uint64_t expectedPayloadStart = 0u;
  if (draw.sectionTableOffset != sizeof(draw) ||
      !checkedMul(draw.sectionCount, sizeof(D9CCommandChunkWireSectionDesc), tableBytes) ||
      !checkedAdd(draw.sectionTableOffset, tableBytes, tableEnd) ||
      !alignUp(tableEnd, alignof(std::uint32_t), expectedPayloadStart) ||
      draw.sectionPayloadOffset != expectedPayloadStart ||
      !rangeValid(payload.size(), draw.sectionTableOffset, tableBytes) ||
      !rangeValid(payload.size(), draw.sectionPayloadOffset, 0u) ||
      (draw.sectionCount != 0u && !pointerAligned(payload.data(), draw.sectionTableOffset,
                                                  alignof(D9CCommandChunkWireSectionDesc)))) {
    return failure(CommandChunkValidationStatus::InvalidSectionTable, recordIndex);
  }
  if (!zeroBytes(payload, tableEnd, draw.sectionPayloadOffset)) {
    return failure(CommandChunkValidationStatus::NonZeroPadding, recordIndex, kNoIndex, kNoIndex,
                   static_cast<std::uint32_t>(tableEnd));
  }

  const auto sections = draw.sectionCount == 0u
                            ? std::span<const D9CCommandChunkWireSectionDesc>{}
                            : std::span<const D9CCommandChunkWireSectionDesc>{
                                  reinterpret_cast<const D9CCommandChunkWireSectionDesc*>(
                                      payload.data() + draw.sectionTableOffset),
                                  draw.sectionCount};
  std::uint64_t expectedSectionOffset = draw.sectionPayloadOffset;
  std::uint16_t previousKind = 0u;
  bool sawTexture = false;
  bool sawStream = false;
  bool sawUpIndex = false;
  bool sawUpVertex = false;
  std::uint32_t upIndexBytes = 0u;
  std::uint32_t upVertexBytes = 0u;

  for (std::uint32_t i = 0u; i < sections.size(); ++i) {
    const auto& desc = sections[i];
    const auto* rule = sectionRule(desc.kind);
    if (!rule || desc.kind <= previousKind) {
      return failure(CommandChunkValidationStatus::InvalidSectionOrder, recordIndex, i);
    }
    previousKind = desc.kind;
    if (desc.elementSize != rule->elementSize || desc.count == 0u || desc.count > rule->maxCount ||
        ((rule->ruleFlags & SectionRuleSingle) != 0u && desc.count != 1u)) {
      return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex, i);
    }

    std::uint64_t expectedBytes = 0u;
    if (!checkedMul(desc.count, desc.elementSize, expectedBytes)) {
      return failure(CommandChunkValidationStatus::InvalidSectionRange, recordIndex, i);
    }
    if ((rule->ruleFlags & SectionRuleConstantRange) != 0u &&
        !checkedAdd(expectedBytes, sizeof(D9CCommandChunkWireConstantRange), expectedBytes)) {
      return failure(CommandChunkValidationStatus::InvalidSectionRange, recordIndex, i);
    }
    if (desc.byteSize != expectedBytes) {
      return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex, i);
    }

    std::uint64_t alignedOffset = 0u;
    std::uint64_t sectionEnd = 0u;
    if (!alignUp(expectedSectionOffset, rule->payloadAlignment, alignedOffset) ||
        desc.payloadOffset != alignedOffset ||
        !rangeValid(payload.size(), desc.payloadOffset, desc.byteSize) ||
        !pointerAligned(payload.data(), desc.payloadOffset, rule->payloadAlignment) ||
        !checkedAdd(desc.payloadOffset, desc.byteSize, sectionEnd)) {
      return failure(CommandChunkValidationStatus::InvalidSectionRange, recordIndex, i);
    }
    if (!zeroBytes(payload, expectedSectionOffset, alignedOffset)) {
      return failure(CommandChunkValidationStatus::NonZeroPadding, recordIndex, i, kNoIndex,
                     static_cast<std::uint32_t>(expectedSectionOffset));
    }

    const auto bytes = payload.subspan(desc.payloadOffset, desc.byteSize);
    if ((rule->ruleFlags & SectionRuleConstantRange) != 0u) {
      D9CCommandChunkWireConstantRange range{};
      const auto limit = constantSectionLimit(desc.kind);
      if (!load(bytes, 0u, range) || range.registerCount != desc.count ||
          static_cast<std::uint64_t>(range.startRegister) + range.registerCount > limit) {
        return failure(CommandChunkValidationStatus::InvalidConstantRange, recordIndex, i);
      }
    } else {
      const auto elementResult =
          validateSectionElements(desc, bytes, recordIndex, i, record, handles, scratch);
      if (!elementResult.valid()) {
        return elementResult;
      }
    }

    if (desc.kind == D9C_COMMAND_CHUNK_SECTION_TEXTURE) {
      sawTexture = true;
      if ((draw.flags & D9C_COMMAND_CHUNK_DRAW_FLAG_FULL_SNAPSHOT) != 0u) {
        if (desc.count != D9C_DRAW_PACKET_MAX_TEXTURES) {
          return failure(CommandChunkValidationStatus::InvalidFullSnapshot, recordIndex, i);
        }
        for (std::uint32_t slot = 0u; slot < desc.count; ++slot) {
          D9CCommandChunkWireTextureBinding value{};
          load(bytes, static_cast<std::uint64_t>(slot) * desc.elementSize, value);
          if (value.slot != slot || value.valid != 1u) {
            return failure(CommandChunkValidationStatus::InvalidFullSnapshot, recordIndex, i);
          }
        }
      }
    } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_STREAM) {
      sawStream = true;
      if ((draw.flags & D9C_COMMAND_CHUNK_DRAW_FLAG_FULL_SNAPSHOT) != 0u) {
        if (desc.count != D9C_DRAW_PACKET_MAX_STREAMS) {
          return failure(CommandChunkValidationStatus::InvalidFullSnapshot, recordIndex, i);
        }
        for (std::uint32_t slot = 0u; slot < desc.count; ++slot) {
          D9CCommandChunkWireStreamBinding value{};
          load(bytes, static_cast<std::uint64_t>(slot) * desc.elementSize, value);
          if (value.slot != slot || value.valid != 1u) {
            return failure(CommandChunkValidationStatus::InvalidFullSnapshot, recordIndex, i);
          }
        }
      }
    } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA) {
      sawUpIndex = true;
      upIndexBytes = desc.byteSize;
    } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA) {
      sawUpVertex = true;
      upVertexBytes = desc.byteSize;
    }
    expectedSectionOffset = sectionEnd;
  }

  if (expectedSectionOffset != payload.size()) {
    return failure(CommandChunkValidationStatus::NonCanonicalPayloadLayout, recordIndex);
  }
  if ((draw.flags & D9C_COMMAND_CHUNK_DRAW_FLAG_FULL_SNAPSHOT) != 0u &&
      (!sawTexture || !sawStream)) {
    return failure(CommandChunkValidationStatus::InvalidFullSnapshot, recordIndex);
  }

  std::uint64_t primitiveElements = 0u;
  std::uint64_t expectedBytes = 0u;
  if (record.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP) {
    if (sawUpIndex || !sawUpVertex ||
        !primitiveElementCount(draw.primitiveType, draw.primitiveCount, primitiveElements) ||
        !checkedMul(primitiveElements, draw.stride, expectedBytes) ||
        expectedBytes != upVertexBytes) {
      return failure(CommandChunkValidationStatus::InvalidUpData, recordIndex);
    }
  } else if (record.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
    const auto indexSize = draw.indexFormat == 102u ? 4u : 2u;
    if (!sawUpIndex || !sawUpVertex ||
        !primitiveElementCount(draw.primitiveType, draw.primitiveCount, primitiveElements) ||
        !checkedMul(primitiveElements, indexSize, expectedBytes) || expectedBytes != upIndexBytes ||
        !checkedMul(draw.numVertices, draw.stride, expectedBytes) ||
        expectedBytes != upVertexBytes) {
      return failure(CommandChunkValidationStatus::InvalidUpData, recordIndex);
    }
  } else if (sawUpIndex || sawUpVertex) {
    return failure(CommandChunkValidationStatus::InvalidUpData, recordIndex);
  }

  return CommandChunkValidationResult{.status = CommandChunkValidationStatus::Valid};
}

CommandChunkValidationResult validateCanonicalRegions(
    const D9CCommandChunkWireHeader& header, std::span<const std::byte> recordBytes,
    std::span<const std::byte> handleBytes, std::span<const std::byte> payload,
    const CommandChunkEnvelope& envelope, ImportedChunkView* out,
    CommandChunkValidationScratch& scratch, bool validateSparseSections = true,
    bool checkCanonicalOffsets = true, bool sharedHandles = false) noexcept {
  if (out) *out = {};
  if (envelope.version != D9C_COMMAND_CHUNK_VERSION || header.version != envelope.version) {
    return failure(CommandChunkValidationStatus::OuterVersionMismatch);
  }
  if (header.headerSize != D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE ||
      header.recordHeaderSize != D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE ||
      header.handleEntrySize != D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE) {
    return failure(CommandChunkValidationStatus::InvalidHeader);
  }
  if (header.reserved0 != 0u || header.reserved1 != 0u) {
    return failure(CommandChunkValidationStatus::NonZeroReserved);
  }
  if (header.recordCount != envelope.recordCount || header.handleCount != envelope.handleCount) {
    return failure(CommandChunkValidationStatus::OuterCountMismatch);
  }
  const auto expectedRecordBytes =
      static_cast<std::uint64_t>(header.recordCount) * header.recordHeaderSize;
  const auto expectedHandleBytes =
      static_cast<std::uint64_t>(header.handleCount) * header.handleEntrySize;
  std::uint64_t expectedHandleOffset = 0u;
  std::uint64_t expectedPayloadOffset = 0u;
  if (checkCanonicalOffsets &&
      (!alignUp(static_cast<std::uint64_t>(header.headerSize) + expectedRecordBytes,
                alignof(D9CCommandChunkWireHandleEntry), expectedHandleOffset) ||
       !alignUp(expectedHandleOffset + expectedHandleBytes, alignof(std::uint32_t),
                expectedPayloadOffset) ||
       header.recordTableOffset != header.headerSize ||
       header.handleTableOffset != expectedHandleOffset ||
       header.payloadArenaOffset != expectedPayloadOffset)) {
    return failure(CommandChunkValidationStatus::NonCanonicalChunkLayout);
  }
  if (recordBytes.size() != expectedRecordBytes || handleBytes.size() != expectedHandleBytes ||
      payload.size() != header.payloadArenaSize) {
    return failure(CommandChunkValidationStatus::NonCanonicalChunkLayout);
  }
  if ((header.recordCount != 0u &&
       !pointerAligned(recordBytes.data(), 0u, alignof(D9CCommandChunkWireRecordHeader))) ||
      (header.handleCount != 0u &&
       !pointerAligned(handleBytes.data(), 0u, alignof(D9CCommandChunkWireHandleEntry))) ||
      (header.payloadArenaSize != 0u &&
       !pointerAligned(payload.data(), 0u, alignof(std::uint32_t)))) {
    return failure(CommandChunkValidationStatus::InvalidAlignment);
  }
  ImportedChunkView candidate{
      .header = header,
      .records =
          header.recordCount == 0u
              ? std::span<const D9CCommandChunkWireRecordHeader>{}
              : std::span<
                    const D9CCommandChunkWireRecordHeader>{reinterpret_cast<
                                                               const D9CCommandChunkWireRecordHeader*>(
                                                               recordBytes.data()),
                                                           header.recordCount},
      .handles =
          header.handleCount == 0u
              ? std::span<const D9CCommandChunkWireHandleEntry>{}
              : std::span<
                    const D9CCommandChunkWireHandleEntry>{reinterpret_cast<
                                                              const D9CCommandChunkWireHandleEntry*>(
                                                              handleBytes.data()),
                                                          header.handleCount},
      .payloadArena = payload,
  };
  try {
    scratch.referencedHandles.resize(header.handleCount);
  } catch (...) {
    return failure(CommandChunkValidationStatus::ScratchAllocationFailed);
  }
  std::fill(scratch.referencedHandles.begin(), scratch.referencedHandles.end(), 0u);
  scratch.sharedHandles = sharedHandles;
  for (std::uint32_t i = 0u; i < candidate.handles.size(); ++i) {
    const auto& handle = candidate.handles[i];
    if (handle.kind > D9C_CHUNK_HANDLE_KIND_QUERY || handle.generation == 0u ||
        handle.objectId == 0u) {
      return failure(CommandChunkValidationStatus::InvalidHandleEntry, kNoIndex, kNoIndex, i);
    }
  }
  std::uint64_t expectedFirstHandle = 0u;
  std::uint64_t expectedPayloadEnd = 0u;
  for (std::uint32_t i = 0u; i < candidate.records.size(); ++i) {
    const auto& record = candidate.records[i];
    const auto* rule = recordRule(record.type);
    if (!rule) return failure(CommandChunkValidationStatus::InvalidRecordType, i);
    if ((record.flags & ~rule->allowedRecordFlags) != 0u)
      return failure(CommandChunkValidationStatus::InvalidRecordFlags, i);
    if (record.reserved0 != 0u || record.reserved1 != 0u)
      return failure(CommandChunkValidationStatus::NonZeroReserved, i);
    const auto handleEnd = static_cast<std::uint64_t>(record.firstHandle) + record.handleCount;
    if (record.firstHandle != expectedFirstHandle || handleEnd > candidate.handles.size())
      return failure(CommandChunkValidationStatus::NonCanonicalHandleSlice, i);
    expectedFirstHandle = handleEnd;
    if (record.handleCount > 1u && record.handleCount <= 8u) {
      for (std::uint32_t a = record.firstHandle; a < handleEnd; ++a) {
        for (std::uint32_t b = a + 1u; b < handleEnd; ++b) {
          const auto& left = candidate.handles[a];
          const auto& right = candidate.handles[b];
          if (left.kind == right.kind && left.generation == right.generation &&
              left.objectId == right.objectId)
            return failure(CommandChunkValidationStatus::InvalidHandleEntry, i, kNoIndex, b);
        }
      }
    } else if (record.handleCount > 8u) {
      constexpr std::uint32_t kStackSlots = 128u;
      std::array<std::uint32_t, kStackSlots> stackTable;
      std::vector<std::uint32_t> heapTable;
      std::uint32_t mask = kStackSlots - 1u;
      std::uint32_t* table = stackTable.data();
      if (record.handleCount * 2u > kStackSlots) {
        std::uint32_t cap = 256u;
        while (cap < record.handleCount * 2u)
          cap <<= 1u;
        heapTable.assign(cap, kNoIndex);
        table = heapTable.data();
        mask = cap - 1u;
      } else {
        stackTable.fill(kNoIndex);
      }
      for (std::uint32_t b = record.firstHandle; b < handleEnd; ++b) {
        const auto& h = candidate.handles[b];
        std::uint64_t key = (static_cast<std::uint64_t>(h.objectId) * 11400714819323198485ull) ^
                            (static_cast<std::uint64_t>(h.generation) * 0x9e3779b97f4a7c15ull) ^
                            h.kind;
        std::uint32_t slot = static_cast<std::uint32_t>((key ^ (key >> 32)) & mask);
        while (table[slot] != kNoIndex) {
          const auto& prev = candidate.handles[table[slot]];
          if (prev.kind == h.kind && prev.generation == h.generation &&
              prev.objectId == h.objectId) {
            return failure(CommandChunkValidationStatus::InvalidHandleEntry, i, kNoIndex, b);
          }
          slot = (slot + 1u) & mask;
        }
        table[slot] = b;
      }
    }
    std::uint64_t alignedPayloadOffset = 0u;
    std::uint64_t payloadEndForRecord = 0u;
    if (!alignUp(expectedPayloadEnd, rule->payloadAlignment, alignedPayloadOffset) ||
        record.payloadOffset != alignedPayloadOffset ||
        record.payloadSize < rule->fixedPayloadSize ||
        !rangeValid(candidate.payloadArena.size(), record.payloadOffset, record.payloadSize) ||
        !checkedAdd(record.payloadOffset, record.payloadSize, payloadEndForRecord) ||
        !pointerAligned(candidate.payloadArena.data(), record.payloadOffset,
                        rule->payloadAlignment))
      return failure(CommandChunkValidationStatus::NonCanonicalPayloadLayout, i);
    if (!zeroBytes(candidate.payloadArena, expectedPayloadEnd, alignedPayloadOffset))
      return failure(CommandChunkValidationStatus::NonZeroPadding, i, kNoIndex, kNoIndex,
                     static_cast<std::uint32_t>(expectedPayloadEnd));
    expectedPayloadEnd = payloadEndForRecord;
    const bool isSparseRule = (rule->ruleFlags & RecordRuleSparseState) != 0u;
    if (!isSparseRule || validateSparseSections) {
      const auto recordPayload =
          candidate.payloadArena.subspan(record.payloadOffset, record.payloadSize);
      const auto recordResult =
          isSparseRule ? validateSparseRecord(recordPayload, i, record, candidate.handles, scratch)
                       : validateFixedRecord(recordPayload, i, record, candidate.handles, scratch);
      if (!recordResult.valid()) return recordResult;
      if (!sharedHandles) {
        for (std::uint32_t handle = record.firstHandle; handle < handleEnd; ++handle) {
          if (scratch.referencedHandles[handle] == 0u)
            return failure(CommandChunkValidationStatus::HandleSliceMismatch, i, kNoIndex, handle);
        }
      }
    }
  }
  if (sharedHandles && validateSparseSections) {
    for (std::uint32_t handle = 0u; handle < candidate.handles.size(); ++handle) {
      if (scratch.referencedHandles[handle] == 0u)
        return failure(CommandChunkValidationStatus::HandleSliceMismatch, kNoIndex, kNoIndex,
                       handle);
    }
  }
  if (expectedFirstHandle != candidate.handles.size())
    return failure(CommandChunkValidationStatus::NonCanonicalHandleSlice);
  if (expectedPayloadEnd != candidate.payloadArena.size())
    return failure(CommandChunkValidationStatus::NonCanonicalPayloadLayout);
  if (out) *out = candidate;
  return CommandChunkValidationResult{.status = CommandChunkValidationStatus::Valid};
}

CommandChunkValidationResult validateSegmentedEnvelopeGeometry(
    const D9CCommandChunkSegmentedTransportV1& transport, std::span<const std::byte> records,
    std::span<const std::byte> handles, std::span<const std::byte> payload,
    const CommandChunkEnvelope& envelope) noexcept {
  if (!commandChunkProducerIdentityImportable(transport.producerIdentity) ||
      !commandChunkProducerIdentityEqual(transport.producerIdentity, envelope.producerIdentity)) {
    return failure(CommandChunkValidationStatus::InvalidSourceIdentity);
  }
  const auto& header = transport.header;
  const auto expectedRecords =
      static_cast<std::uint64_t>(header.recordCount) * sizeof(D9CCommandChunkWireRecordHeader);
  const auto expectedHandles =
      static_cast<std::uint64_t>(header.handleCount) * sizeof(D9CCommandChunkWireHandleEntry);
  std::uint64_t handleOffset = 0u;
  std::uint64_t payloadOffset = 0u;
  std::uint64_t totalBytes = 0u;
  if (!checkedAdd(header.headerSize, expectedRecords, handleOffset) ||
      !alignUp(handleOffset, alignof(D9CCommandChunkWireHandleEntry), handleOffset) ||
      !checkedAdd(handleOffset, expectedHandles, payloadOffset) ||
      !alignUp(payloadOffset, alignof(std::uint32_t), payloadOffset) ||
      !checkedAdd(payloadOffset, header.payloadArenaSize, totalBytes) ||
      totalBytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES ||
      transport.recordBytes != expectedRecords || transport.handleBytes != expectedHandles ||
      transport.payloadBytes != header.payloadArenaSize || transport.recordReserved != 0u ||
      transport.handleReserved != 0u || transport.payloadReserved != 0u ||
      header.recordTableOffset != header.headerSize || header.handleTableOffset != handleOffset ||
      header.payloadArenaOffset != payloadOffset || records.size() != expectedRecords ||
      handles.size() != expectedHandles || payload.size() != header.payloadArenaSize) {
    return failure(CommandChunkValidationStatus::NonCanonicalChunkLayout);
  }
  if (envelope.version != D9C_COMMAND_CHUNK_VERSION || header.version != envelope.version) {
    return failure(CommandChunkValidationStatus::OuterVersionMismatch);
  }
  if (header.headerSize != D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE ||
      header.recordHeaderSize != D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE ||
      header.handleEntrySize != D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE) {
    return failure(CommandChunkValidationStatus::InvalidHeader);
  }
  if (header.reserved0 != 0u || header.reserved1 != 0u) {
    return failure(CommandChunkValidationStatus::NonZeroReserved);
  }
  if (header.recordCount != envelope.recordCount || header.handleCount != envelope.handleCount) {
    return failure(CommandChunkValidationStatus::OuterCountMismatch);
  }
  if ((expectedRecords != 0u &&
       !pointerAligned(records.data(), 0u, alignof(D9CCommandChunkWireRecordHeader))) ||
      (expectedHandles != 0u &&
       !pointerAligned(handles.data(), 0u, alignof(D9CCommandChunkWireHandleEntry))) ||
      (header.payloadArenaSize != 0u &&
       !pointerAligned(payload.data(), 0u, alignof(std::uint32_t)))) {
    return failure(CommandChunkValidationStatus::InvalidAlignment);
  }
  return CommandChunkValidationResult{.status = CommandChunkValidationStatus::Valid};
}

}  // namespace

ImportedSectionView ImportedRecordView::section(std::size_t index) const noexcept {
  if (index >= sections.size()) {
    return {};
  }
  const auto& descriptor = sections[index];
  if (!rangeValid(payload.size(), descriptor.payloadOffset, descriptor.byteSize)) {
    return {};
  }
  return ImportedSectionView{
      .descriptor = descriptor,
      .payload = payload.subspan(descriptor.payloadOffset, descriptor.byteSize),
  };
}

ImportedRecordView ImportedChunkView::record(std::size_t index) const noexcept {
  if (index >= records.size()) {
    return {};
  }
  const auto header = records[index];
  if (!rangeValid(payloadArena.size(), header.payloadOffset, header.payloadSize) ||
      header.firstHandle > handles.size() ||
      header.handleCount > handles.size() - header.firstHandle) {
    return {};
  }
  ImportedRecordView view{
      .header = header,
      .payload = payloadArena.subspan(header.payloadOffset, header.payloadSize),
      .handles = handles.subspan(header.firstHandle, header.handleCount),
  };
  const auto* rule = recordRule(header.type);
  if (!rule || (rule->ruleFlags & RecordRuleSparseState) == 0u ||
      view.payload.size() < sizeof(view.drawHeader)) {
    return view;
  }
  std::memcpy(&view.drawHeader, view.payload.data(), sizeof(view.drawHeader));
  std::uint64_t tableBytes = 0u;
  if (!checkedMul(view.drawHeader.sectionCount, sizeof(D9CCommandChunkWireSectionDesc),
                  tableBytes) ||
      !rangeValid(view.payload.size(), view.drawHeader.sectionTableOffset, tableBytes) ||
      (view.drawHeader.sectionCount != 0u &&
       !pointerAligned(view.payload.data(), view.drawHeader.sectionTableOffset,
                       alignof(D9CCommandChunkWireSectionDesc)))) {
    return view;
  }
  view.sections = view.drawHeader.sectionCount == 0u
                      ? std::span<const D9CCommandChunkWireSectionDesc>{}
                      : std::span<const D9CCommandChunkWireSectionDesc>{
                            reinterpret_cast<const D9CCommandChunkWireSectionDesc*>(
                                view.payload.data() + view.drawHeader.sectionTableOffset),
                            view.drawHeader.sectionCount};
  return view;
}

CommandChunkValidationResult validateCommandChunkWithMode(std::span<const std::byte> blob,
                                                          const CommandChunkEnvelope& envelope,
                                                          ImportedChunkView* out,
                                                          CommandChunkValidationScratch& scratch,
                                                          bool validateSectionBodies) noexcept {
  if (out) {
    *out = {};
  }
  if (!commandChunkProducerIdentityImportable(envelope.producerIdentity)) {
    return failure(CommandChunkValidationStatus::InvalidSourceIdentity);
  }
  D9CCommandChunkWireHeader header{};
  if (!load(blob, 0u, header)) {
    return failure(CommandChunkValidationStatus::MissingHeader);
  }
  if (envelope.version != D9C_COMMAND_CHUNK_VERSION || header.version != envelope.version) {
    return failure(CommandChunkValidationStatus::OuterVersionMismatch);
  }
  if (header.headerSize != D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE ||
      header.recordHeaderSize != D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE ||
      header.handleEntrySize != D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE) {
    return failure(CommandChunkValidationStatus::InvalidHeader);
  }
  if (header.reserved0 != 0u || header.reserved1 != 0u) {
    return failure(CommandChunkValidationStatus::NonZeroReserved);
  }
  if (header.recordCount != envelope.recordCount || header.handleCount != envelope.handleCount) {
    return failure(CommandChunkValidationStatus::OuterCountMismatch);
  }
  if (!pointerAligned(blob.data(), 0u, alignof(D9CCommandChunkWireHeader))) {
    return failure(CommandChunkValidationStatus::InvalidAlignment);
  }

  std::uint64_t recordBytes = 0u;
  std::uint64_t handleBytes = 0u;
  std::uint64_t recordEnd = 0u;
  std::uint64_t expectedHandleOffset = 0u;
  std::uint64_t handleEnd = 0u;
  std::uint64_t expectedPayloadOffset = 0u;
  std::uint64_t blobEnd = 0u;
  if (!checkedMul(header.recordCount, header.recordHeaderSize, recordBytes) ||
      !checkedMul(header.handleCount, header.handleEntrySize, handleBytes) ||
      !checkedAdd(header.recordTableOffset, recordBytes, recordEnd) ||
      !alignUp(recordEnd, alignof(D9CCommandChunkWireHandleEntry), expectedHandleOffset) ||
      !checkedAdd(header.handleTableOffset, handleBytes, handleEnd) ||
      !alignUp(handleEnd, alignof(std::uint32_t), expectedPayloadOffset) ||
      !checkedAdd(header.payloadArenaOffset, header.payloadArenaSize, blobEnd) ||
      header.recordTableOffset != header.headerSize ||
      header.handleTableOffset != expectedHandleOffset ||
      header.payloadArenaOffset != expectedPayloadOffset || blobEnd != blob.size() ||
      !rangeValid(blob.size(), header.recordTableOffset, recordBytes) ||
      !rangeValid(blob.size(), header.handleTableOffset, handleBytes) ||
      !rangeValid(blob.size(), header.payloadArenaOffset, header.payloadArenaSize)) {
    return failure(CommandChunkValidationStatus::NonCanonicalChunkLayout);
  }
  if (!zeroBytes(blob, recordEnd, header.handleTableOffset) ||
      !zeroBytes(blob, handleEnd, header.payloadArenaOffset)) {
    return failure(CommandChunkValidationStatus::NonZeroPadding);
  }
  if ((header.recordCount != 0u && !pointerAligned(blob.data(), header.recordTableOffset,
                                                   alignof(D9CCommandChunkWireRecordHeader))) ||
      (header.handleCount != 0u && !pointerAligned(blob.data(), header.handleTableOffset,
                                                   alignof(D9CCommandChunkWireHandleEntry))) ||
      (header.payloadArenaSize != 0u &&
       !pointerAligned(blob.data(), header.payloadArenaOffset, alignof(std::uint32_t)))) {
    return failure(CommandChunkValidationStatus::InvalidAlignment);
  }

  // Keep all record/handle/payload semantics in the same validator used by
  // SegmentedTransportV1. The contiguous envelope above contributes only its
  // physical blob geometry and padding checks.
  return validateCanonicalRegions(header, blob.subspan(header.recordTableOffset, recordBytes),
                                  blob.subspan(header.handleTableOffset, handleBytes),
                                  blob.subspan(header.payloadArenaOffset, header.payloadArenaSize),
                                  envelope, out, scratch, validateSectionBodies);
}

CommandChunkValidationResult validateCommandChunk(std::span<const std::byte> blob,
                                                  const CommandChunkEnvelope& envelope,
                                                  ImportedChunkView* out,
                                                  CommandChunkValidationScratch& scratch) noexcept {
  return validateCommandChunkWithMode(blob, envelope, out, scratch, true);
}

CommandChunkValidationResult validateContiguousChunkIngressHeader(
    std::span<const std::byte> blob, const CommandChunkEnvelope& envelope,
    ImportedChunkView* out) noexcept {
  thread_local CommandChunkValidationScratch scratch;
  return validateCommandChunkWithMode(blob, envelope, out, scratch, false);
}

CommandChunkValidationResult validateCommandChunk(std::span<const std::byte> blob,
                                                  const CommandChunkEnvelope& envelope,
                                                  ImportedChunkView* out) noexcept {
  thread_local CommandChunkValidationScratch scratch;
  return validateCommandChunk(blob, envelope, out, scratch);
}

namespace {

bool regionsPairwiseDisjoint(std::size_t blobSize, const D9CCommandChunkWireHeader& header,
                             std::uint64_t recordBytes, std::uint64_t handleBytes) noexcept {
  struct Span {
    std::uint64_t begin;
    std::uint64_t end;
  };
  std::uint64_t recEnd = 0u;
  std::uint64_t hdlEnd = 0u;
  std::uint64_t payEnd = 0u;
  if (!checkedAdd(header.recordTableOffset, recordBytes, recEnd) ||
      !checkedAdd(header.handleTableOffset, handleBytes, hdlEnd) ||
      !checkedAdd(header.payloadArenaOffset, header.payloadArenaSize, payEnd)) {
    return false;
  }
  const std::array<Span, 4> spans{{
      {0u, D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE},
      {header.recordTableOffset, recEnd},
      {header.handleTableOffset, hdlEnd},
      {header.payloadArenaOffset, payEnd},
  }};
  for (std::size_t i = 0u; i < spans.size(); ++i) {
    if (spans[i].begin > spans[i].end || spans[i].end > blobSize) return false;
    if (i != 0u && spans[i].begin < D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE) {
      return false;
    }
    for (std::size_t j = i + 1u; j < spans.size(); ++j) {
      if (spans[i].end > spans[j].begin && spans[j].end > spans[i].begin) {
        return false;
      }
    }
  }
  return true;
}

}  // namespace

CommandChunkValidationResult validatePayloadFirstCommandChunk(std::span<const std::byte> blob,
                                                              const CommandChunkEnvelope& envelope,
                                                              ImportedChunkView* out,
                                                              bool sharedHandles) noexcept {
  if (out) *out = {};
  if (!commandChunkProducerIdentityImportable(envelope.producerIdentity)) {
    return failure(CommandChunkValidationStatus::InvalidSourceIdentity);
  }
  D9CCommandChunkWireHeader header{};
  if (!load(blob, 0u, header)) {
    return failure(CommandChunkValidationStatus::MissingHeader);
  }
  if (envelope.version != D9C_COMMAND_CHUNK_VERSION || header.version != envelope.version) {
    return failure(CommandChunkValidationStatus::OuterVersionMismatch);
  }
  if (header.headerSize != D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE ||
      header.recordHeaderSize != D9C_COMMAND_CHUNK_WIRE_RECORD_HEADER_SIZE ||
      header.handleEntrySize != D9C_COMMAND_CHUNK_WIRE_HANDLE_ENTRY_SIZE) {
    return failure(CommandChunkValidationStatus::InvalidHeader);
  }
  if (header.reserved0 != 0u || header.reserved1 != 0u) {
    return failure(CommandChunkValidationStatus::NonZeroReserved);
  }
  if (header.recordCount != envelope.recordCount || header.handleCount != envelope.handleCount) {
    return failure(CommandChunkValidationStatus::OuterCountMismatch);
  }
  if (!pointerAligned(blob.data(), 0u, alignof(D9CCommandChunkWireHeader))) {
    return failure(CommandChunkValidationStatus::InvalidAlignment);
  }
  constexpr std::uint64_t kPayloadFirstOffset = 64u;
  std::uint64_t payloadEnd = 0u;
  std::uint64_t expectedRecordOffset = 0u;
  std::uint64_t recordBytes = 0u;
  std::uint64_t handleBytes = 0u;
  std::uint64_t recordEnd = 0u;
  std::uint64_t blobEnd = 0u;
  if (header.payloadArenaOffset != kPayloadFirstOffset ||
      !checkedAdd(header.payloadArenaOffset, header.payloadArenaSize, payloadEnd) ||
      !alignUp(payloadEnd, alignof(D9CCommandChunkWireRecordHeader), expectedRecordOffset) ||
      !checkedMul(header.recordCount, header.recordHeaderSize, recordBytes) ||
      !checkedMul(header.handleCount, header.handleEntrySize, handleBytes) ||
      header.recordTableOffset != expectedRecordOffset ||
      !checkedAdd(header.recordTableOffset, recordBytes, recordEnd) ||
      header.handleTableOffset != recordEnd ||
      !checkedAdd(header.handleTableOffset, handleBytes, blobEnd) || blobEnd != blob.size() ||
      !zeroBytes(blob, sizeof(header), header.payloadArenaOffset) ||
      !zeroBytes(blob, payloadEnd, header.recordTableOffset)) {
    return failure(CommandChunkValidationStatus::NonCanonicalChunkLayout);
  }
  if ((header.recordCount != 0u && !pointerAligned(blob.data(), header.recordTableOffset,
                                                   alignof(D9CCommandChunkWireRecordHeader))) ||
      (header.handleCount != 0u && !pointerAligned(blob.data(), header.handleTableOffset,
                                                   alignof(D9CCommandChunkWireHandleEntry))) ||
      (header.payloadArenaSize != 0u &&
       !pointerAligned(blob.data(), header.payloadArenaOffset, alignof(std::uint32_t)))) {
    return failure(CommandChunkValidationStatus::InvalidAlignment);
  }
  thread_local CommandChunkValidationScratch scratch;
  return validateCanonicalRegions(header, blob.subspan(header.recordTableOffset, recordBytes),
                                  blob.subspan(header.handleTableOffset, handleBytes),
                                  blob.subspan(header.payloadArenaOffset, header.payloadArenaSize),
                                  envelope, out, scratch, true, false, sharedHandles);
}

bool importPrevalidatedCommandChunk(std::span<const std::byte> blob,
                                    const CommandChunkEnvelope& envelope,
                                    ImportedChunkView& out) noexcept {
  out = {};
  if (!commandChunkProducerIdentityImportable(envelope.producerIdentity)) {
    return false;
  }
  D9CCommandChunkWireHeader header{};
  if (!load(blob, 0u, header) || envelope.version != D9C_COMMAND_CHUNK_VERSION ||
      header.version != envelope.version ||
      header.headerSize != D9C_COMMAND_CHUNK_WIRE_HEADER_SIZE ||
      header.recordCount != envelope.recordCount || header.handleCount != envelope.handleCount ||
      header.recordHeaderSize != sizeof(D9CCommandChunkWireRecordHeader) ||
      header.handleEntrySize != sizeof(D9CCommandChunkWireHandleEntry) || header.reserved0 != 0u ||
      header.reserved1 != 0u) {
    return false;
  }

  std::uint64_t recordBytes = 0u;
  std::uint64_t handleBytes = 0u;
  if (!checkedMul(header.recordCount, header.recordHeaderSize, recordBytes) ||
      !checkedMul(header.handleCount, header.handleEntrySize, handleBytes) ||
      !rangeValid(blob.size(), header.recordTableOffset, recordBytes) ||
      !rangeValid(blob.size(), header.handleTableOffset, handleBytes) ||
      !rangeValid(blob.size(), header.payloadArenaOffset, header.payloadArenaSize) ||
      !regionsPairwiseDisjoint(blob.size(), header, recordBytes, handleBytes) ||
      (header.recordCount != 0u && !pointerAligned(blob.data(), header.recordTableOffset,
                                                   alignof(D9CCommandChunkWireRecordHeader))) ||
      (header.handleCount != 0u && !pointerAligned(blob.data(), header.handleTableOffset,
                                                   alignof(D9CCommandChunkWireHandleEntry))) ||
      (header.payloadArenaSize != 0u &&
       !pointerAligned(blob.data(), header.payloadArenaOffset, alignof(std::uint32_t)))) {
    return false;
  }

  const auto records = header.recordCount == 0u
                           ? std::span<const D9CCommandChunkWireRecordHeader>{}
                           : std::span<const D9CCommandChunkWireRecordHeader>{
                                 reinterpret_cast<const D9CCommandChunkWireRecordHeader*>(
                                     blob.data() + header.recordTableOffset),
                                 header.recordCount};
  for (const auto& rec : records) {
    if (!recordRule(rec.type) || rec.payloadOffset > header.payloadArenaSize ||
        rec.payloadSize > header.payloadArenaSize - rec.payloadOffset ||
        rec.firstHandle > header.handleCount ||
        rec.handleCount > header.handleCount - rec.firstHandle) {
      return false;
    }
  }

  out = ImportedChunkView{
      .header = header,
      .records = records,
      .handles =
          header.handleCount == 0u
              ? std::span<const D9CCommandChunkWireHandleEntry>{}
              : std::span<
                    const D9CCommandChunkWireHandleEntry>{reinterpret_cast<
                                                              const D9CCommandChunkWireHandleEntry*>(
                                                              blob.data() +
                                                              header.handleTableOffset),
                                                          header.handleCount},
      .payloadArena = blob.subspan(header.payloadArenaOffset, header.payloadArenaSize),
  };
  return true;
}

CommandChunkValidationResult validateSegmentedCommandChunk(
    const D9CCommandChunkSegmentedTransportV1& transport, std::span<const std::byte> records,
    std::span<const std::byte> handles, std::span<const std::byte> payload,
    const CommandChunkEnvelope& envelope, ImportedChunkView* out) noexcept {
  if (out) *out = {};
  const auto envelopeResult =
      validateSegmentedEnvelopeGeometry(transport, records, handles, payload, envelope);
  if (!envelopeResult.valid()) return envelopeResult;
  const auto& header = transport.header;
  thread_local CommandChunkValidationScratch scratch;
  return validateCanonicalRegions(header, records, handles, payload, envelope, out, scratch);
}

CommandChunkValidationResult validateSegmentedCommandChunkEnvelope(
    const D9CCommandChunkSegmentedTransportV1& transport, std::span<const std::byte> records,
    std::span<const std::byte> handles, std::span<const std::byte> payload,
    const CommandChunkEnvelope& envelope) noexcept {
  return validateSegmentedEnvelopeGeometry(transport, records, handles, payload, envelope);
}

CommandChunkValidationResult validateSegmentedChunkIngressHeader(
    const D9CCommandChunkSegmentedTransportV1& transport, std::span<const std::byte> records,
    std::span<const std::byte> handles, std::span<const std::byte> payload,
    const CommandChunkEnvelope& envelope, ImportedChunkView* out) noexcept {
  if (out) *out = {};
  const auto envelopeResult =
      validateSegmentedEnvelopeGeometry(transport, records, handles, payload, envelope);
  if (!envelopeResult.valid()) return envelopeResult;
  const auto& header = transport.header;
  thread_local CommandChunkValidationScratch scratch;
  return validateCanonicalRegions(header, records, handles, payload, envelope, out, scratch, false);
}

bool importPrevalidatedSegmentedCommandChunk(const D9CCommandChunkWireHeader& header,
                                             std::span<const std::byte> records,
                                             std::span<const std::byte> handles,
                                             std::span<const std::byte> payload,
                                             const CommandChunkEnvelope& envelope,
                                             ImportedChunkView& out) noexcept {
  out = {};
  const auto expectedRecords =
      static_cast<std::uint64_t>(header.recordCount) * sizeof(D9CCommandChunkWireRecordHeader);
  const auto expectedHandles =
      static_cast<std::uint64_t>(header.handleCount) * sizeof(D9CCommandChunkWireHandleEntry);
  std::uint64_t handleOffset = 0u;
  std::uint64_t payloadOffset = 0u;
  std::uint64_t totalBytes = 0u;
  if (!checkedAdd(header.headerSize, expectedRecords, handleOffset) ||
      !alignUp(handleOffset, alignof(D9CCommandChunkWireHandleEntry), handleOffset) ||
      !checkedAdd(handleOffset, expectedHandles, payloadOffset) ||
      !alignUp(payloadOffset, alignof(std::uint32_t), payloadOffset) ||
      header.recordTableOffset != header.headerSize || header.handleTableOffset != handleOffset ||
      header.payloadArenaOffset != payloadOffset || records.size() != expectedRecords ||
      handles.size() != expectedHandles || payload.size() != header.payloadArenaSize ||
      !checkedAdd(payloadOffset, header.payloadArenaSize, totalBytes) ||
      totalBytes > D9C_COMMAND_CHUNK_MAX_TOTAL_WIRE_BYTES ||
      (header.recordCount != 0u &&
       !pointerAligned(records.data(), 0u, alignof(D9CCommandChunkWireRecordHeader))) ||
      (header.handleCount != 0u &&
       !pointerAligned(handles.data(), 0u, alignof(D9CCommandChunkWireHandleEntry))) ||
      (header.payloadArenaSize != 0u &&
       !pointerAligned(payload.data(), 0u, alignof(std::uint32_t)))) {
    return false;
  }
  if (header.version != envelope.version || header.recordCount != envelope.recordCount ||
      header.handleCount != envelope.handleCount ||
      header.recordHeaderSize != sizeof(D9CCommandChunkWireRecordHeader) ||
      header.handleEntrySize != sizeof(D9CCommandChunkWireHandleEntry)) {
    return false;
  }
  out = ImportedChunkView{
      .header = header,
      .records =
          header.recordCount == 0u
              ? std::span<const D9CCommandChunkWireRecordHeader>{}
              : std::span<
                    const D9CCommandChunkWireRecordHeader>{reinterpret_cast<
                                                               const D9CCommandChunkWireRecordHeader*>(
                                                               records.data()),
                                                           header.recordCount},
      .handles =
          header.handleCount == 0u
              ? std::span<const D9CCommandChunkWireHandleEntry>{}
              : std::span<
                    const D9CCommandChunkWireHandleEntry>{reinterpret_cast<
                                                              const D9CCommandChunkWireHandleEntry*>(
                                                              handles.data()),
                                                          header.handleCount},
      .payloadArena = payload,
  };
  return true;
}

}  // namespace dxmt9::d3d9
