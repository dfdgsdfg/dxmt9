#include "device_c_chunk_validate.hpp"
#include "wire/d3d9_uma_const_ring.hpp"
#include "wire/generated/d3d9_fvf_topology_tables.generated.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <limits>
#include <vector>

namespace dxmt9::d3d9 {

namespace {

constexpr std::uint32_t kNoIndex = 0xffffffffu;

static_assert(
    [] {
      for (const auto& r : kRecordRules) {
        if (!std::has_single_bit(r.payloadAlignment)) return false;
      }
      for (const auto& s : kSectionRules) {
        if (!std::has_single_bit(s.payloadAlignment)) return false;
      }
      for (const auto& f : kSectionHandleFieldRules) {
        if (!f.nullable) return false;
      }
      return true;
    }(),
    "rule alignments must be powers of two and section handles must be nullable");
static_assert(D9C_COMMAND_CHUNK_SECTION_COUNT < 32u,
              "kValidatedSectionKindMask requires < 32 section kinds");
static_assert(D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA >= D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA &&
                  D9C_COMMAND_CHUNK_SECTION_UMA_UP >= D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA,
              "UP section kinds must be >= UP_INDEX_DATA");

constexpr std::uint32_t kValidatedSectionKindMask =
    (1u << D9C_COMMAND_CHUNK_SECTION_TEXTURE) | (1u << D9C_COMMAND_CHUNK_SECTION_STREAM) |
    (1u << D9C_COMMAND_CHUNK_SECTION_SHADER) | (1u << D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT) |
    (1u << D9C_COMMAND_CHUNK_SECTION_INDEX_BUFFER) |
    (1u << D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET) |
    (1u << D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL) | (1u << D9C_COMMAND_CHUNK_SECTION_CLIP_PLANE) |
    (1u << D9C_COMMAND_CHUNK_SECTION_LIGHT) | (1u << D9C_COMMAND_CHUNK_SECTION_LIGHT_ENABLE) |
    (1u << D9C_COMMAND_CHUNK_SECTION_TRANSFORM) | (1u << D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK);

struct RecordHandleFieldSlice {
  std::uint8_t begin = 0u;
  std::uint8_t count = 0u;
};

inline constexpr auto kRecordHandleFieldSlices = [] {
  std::array<RecordHandleFieldSlice, kRecordRuleIndex.size()> slices{};
  for (std::size_t i = 0u; i < kRecordHandleFieldRules.size();) {
    const std::uint32_t t = kRecordHandleFieldRules[i].recordType;
    std::size_t j = i + 1u;
    while (j < kRecordHandleFieldRules.size() && kRecordHandleFieldRules[j].recordType == t) {
      ++j;
    }
    if (t < slices.size()) {
      slices[t] = {static_cast<std::uint8_t>(i), static_cast<std::uint8_t>(j - i)};
    }
    i = j;
  }
  return slices;
}();

static_assert(
    [] {
      std::size_t covered = 0u;
      for (const auto& s : kRecordHandleFieldSlices) {
        covered += s.count;
      }
      if (covered != kRecordHandleFieldRules.size()) return false;
      for (std::size_t i = 0u; i < kRecordHandleFieldRules.size(); ++i) {
        const auto t = kRecordHandleFieldRules[i].recordType;
        if (t >= kRecordHandleFieldSlices.size()) return false;
        const auto s = kRecordHandleFieldSlices[t];
        if (i < s.begin || i >= static_cast<std::size_t>(s.begin) + s.count) return false;
      }
      return true;
    }(),
    "kRecordHandleFieldRules must be grouped contiguously by recordType");

bool checkedAdd(std::uint64_t a, std::uint64_t b, std::uint64_t& out) {
#if defined(__clang__) || defined(__GNUC__)
  return !__builtin_add_overflow(a, b, &out);
#else
  if (a > std::numeric_limits<std::uint64_t>::max() - b) {
    return false;
  }
  out = a + b;
  return true;
#endif
}

bool checkedMul(std::uint64_t a, std::uint64_t b, std::uint64_t& out) {
#if defined(__clang__) || defined(__GNUC__)
  return !__builtin_mul_overflow(a, b, &out);
#else
  if (a != 0u && b > std::numeric_limits<std::uint64_t>::max() / a) {
    return false;
  }
  out = a * b;
  return true;
#endif
}

bool alignUp(std::uint64_t value, std::uint32_t alignment, std::uint64_t& out) {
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
  return ((reinterpret_cast<std::uintptr_t>(base) + offset) & (alignment - 1u)) == 0u;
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
  // Single source of truth proved in FvfTopologySemantics.lean (R-VERIF-30.2):
  // primitiveCount == 0 yields 0 across all topologies, matching PE's UP payload sizing.
  const auto checked = generated::checkedPrimitiveVertexCount(type, primitiveCount);
  if (!checked.has_value()) {
    return false;
  }
  count = *checked;
  return true;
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
    const D9CCommandChunkWireRecordHeader& record, const RecordRule& rule,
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
    const auto expected =
        sizeof(fixed) + static_cast<std::uint64_t>(fixed.registerCount) * elementSize;
    if (registerEnd > limit || expected != payload.size()) {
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
      const auto expected = static_cast<std::uint64_t>(fixed.rectOffset) +
                            static_cast<std::uint64_t>(fixed.rectCount) * sizeof(D9CRect);
      if (fixed.rectOffset != sizeof(fixed) || expected != payload.size()) {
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
      if (fixed.hasSrcRect && (fixed.srcRect.left < 0 || fixed.srcRect.top < 0 ||
                               fixed.srcRect.right <= fixed.srcRect.left ||
                               fixed.srcRect.bottom <= fixed.srcRect.top)) {
        return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
      }
      if (fixed.hasDstPoint && (fixed.dstPoint.left < 0 || fixed.dstPoint.top < 0)) {
        return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
      }
      break;
    }
    case D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE: {
      D9CCommandRecordUploadTextureSubresource fixed{};
      if (payload.size() != sizeof(fixed) || !load(payload, 0u, fixed)) {
        return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
      }
      if (fixed.reserved0 != 0u) {
        return failure(CommandChunkValidationStatus::NonZeroReserved, recordIndex);
      }
      if (fixed.byteSize == 0u || fixed.width == 0u || fixed.height == 0u || fixed.rowPitch == 0u ||
          fixed.rowPitch > fixed.byteSize) {
        return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
      }
      break;
    }
    case D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES: {
      D9CCommandRecordCommitSharedUploadRanges fixed{};
      if (!load(payload, 0u, fixed) || fixed.rangeCount == 0u || fixed.reserved0 != 0u ||
          record.handleCount != 0u) {
        return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
      }
      const auto expected = sizeof(fixed) + static_cast<std::uint64_t>(fixed.rangeCount) *
                                                sizeof(D9CBufferRangeUpload);
      if (expected != payload.size()) {
        return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
      }
      break;
    }
    default: {
      if (payload.size() != rule.fixedPayloadSize) {
        return failure(CommandChunkValidationStatus::InvalidPayloadSize, recordIndex);
      }
      break;
    }
  }

  if (type < kRecordHandleFieldSlices.size()) {
    const auto slice = kRecordHandleFieldSlices[type];
    for (std::uint32_t k = 0u; k < slice.count; ++k) {
      const auto& field = kRecordHandleFieldRules[slice.begin + k];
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
  }
  return CommandChunkValidationResult{.status = CommandChunkValidationStatus::Valid};
}

CommandChunkValidationResult validateSectionElements(
    const D9CCommandChunkWireSectionDesc& desc, std::span<const std::byte> bytes,
    std::uint32_t recordIndex, std::uint32_t sectionIndex,
    const D9CCommandChunkWireRecordHeader& record,
    std::span<const D9CCommandChunkWireHandleEntry> handles,
    CommandChunkValidationScratch& scratch) {
  const std::uint32_t handleLimit = static_cast<std::uint32_t>(handles.size());
  const std::uint32_t minHandle = scratch.sharedHandles ? 0u : record.firstHandle;
  const std::uint32_t maxHandle =
      scratch.sharedHandles ? handleLimit : (record.firstHandle + record.handleCount);
  const auto* handlesData = handles.data();
  auto* referenced = scratch.referencedHandles.data();
  const auto* data = bytes.data();

  auto checkHandle = [&](std::uint32_t handleIndex, std::uint32_t expectedKind) noexcept -> bool {
    if (handleIndex == D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) {
      return true;
    }
    if (handleIndex < minHandle || handleIndex >= maxHandle ||
        handlesData[handleIndex].kind != expectedKind) [[unlikely]] {
      return false;
    }
    referenced[handleIndex] = 1u;
    return true;
  };

  std::int32_t lastSlot = -1;
  switch (desc.kind) {
    case D9C_COMMAND_CHUNK_SECTION_TEXTURE: {
      for (std::uint32_t i = 0u; i < desc.count; ++i) {
        const std::size_t elemOff =
            static_cast<std::size_t>(i) * sizeof(D9CCommandChunkWireTextureBinding);
        D9CCommandChunkWireTextureBinding value;
        std::memcpy(&value, data + elemOff, sizeof(value));
        if (!checkHandle(value.handleIndex, D9C_CHUNK_HANDLE_KIND_TEXTURE)) [[unlikely]] {
          return failure(
              CommandChunkValidationStatus::InvalidHandleReference, recordIndex, sectionIndex,
              value.handleIndex,
              static_cast<std::uint32_t>(desc.payloadOffset + elemOff +
                                         offsetof(D9CCommandChunkWireTextureBinding, handleIndex)));
        }
        if (value.slot >= D9C_DRAW_PACKET_MAX_TEXTURES || !isBoolean(value.valid) ||
            value.reserved0 != 0u ||
            (!value.valid && value.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) ||
            static_cast<std::int32_t>(value.slot) <= lastSlot) [[unlikely]] {
          return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                         sectionIndex);
        }
        lastSlot = static_cast<std::int32_t>(value.slot);
      }
      break;
    }
    case D9C_COMMAND_CHUNK_SECTION_STREAM: {
      for (std::uint32_t i = 0u; i < desc.count; ++i) {
        const std::size_t elemOff =
            static_cast<std::size_t>(i) * sizeof(D9CCommandChunkWireStreamBinding);
        D9CCommandChunkWireStreamBinding value;
        std::memcpy(&value, data + elemOff, sizeof(value));
        if (!checkHandle(value.handleIndex, D9C_CHUNK_HANDLE_KIND_BUFFER)) [[unlikely]] {
          return failure(
              CommandChunkValidationStatus::InvalidHandleReference, recordIndex, sectionIndex,
              value.handleIndex,
              static_cast<std::uint32_t>(desc.payloadOffset + elemOff +
                                         offsetof(D9CCommandChunkWireStreamBinding, handleIndex)));
        }
        if (value.slot >= D9C_DRAW_PACKET_MAX_STREAMS || !isBoolean(value.valid) ||
            value.reserved0 != 0u ||
            (!value.valid && value.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) ||
            static_cast<std::int32_t>(value.slot) <= lastSlot) [[unlikely]] {
          return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                         sectionIndex);
        }
        lastSlot = static_cast<std::int32_t>(value.slot);
      }
      break;
    }
    case D9C_COMMAND_CHUNK_SECTION_SHADER: {
      for (std::uint32_t i = 0u; i < desc.count; ++i) {
        const std::size_t elemOff =
            static_cast<std::size_t>(i) * sizeof(D9CCommandChunkWireShaderBinding);
        D9CCommandChunkWireShaderBinding value;
        std::memcpy(&value, data + elemOff, sizeof(value));
        if (!checkHandle(value.handleIndex, D9C_CHUNK_HANDLE_KIND_SHADER)) [[unlikely]] {
          return failure(
              CommandChunkValidationStatus::InvalidHandleReference, recordIndex, sectionIndex,
              value.handleIndex,
              static_cast<std::uint32_t>(desc.payloadOffset + elemOff +
                                         offsetof(D9CCommandChunkWireShaderBinding, handleIndex)));
        }
        if (value.stage > D9C_COMMAND_CHUNK_SHADER_STAGE_PIXEL || !isBoolean(value.valid) ||
            value.reserved0 != 0u ||
            (!value.valid && value.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) ||
            static_cast<std::int32_t>(value.stage) <= lastSlot) [[unlikely]] {
          return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                         sectionIndex);
        }
        lastSlot = static_cast<std::int32_t>(value.stage);
      }
      break;
    }
    case D9C_COMMAND_CHUNK_SECTION_VERTEX_INPUT: {
      D9CCommandChunkWireVertexInput value;
      std::memcpy(&value, data, sizeof(value));
      if (!checkHandle(value.handleIndex, D9C_CHUNK_HANDLE_KIND_VERTEX_DECL)) [[unlikely]] {
        return failure(
            CommandChunkValidationStatus::InvalidHandleReference, recordIndex, sectionIndex,
            value.handleIndex,
            static_cast<std::uint32_t>(desc.payloadOffset +
                                       offsetof(D9CCommandChunkWireVertexInput, handleIndex)));
      }
      if (!isBoolean(value.valid) || value.kind > D9C_COMMAND_CHUNK_VERTEX_INPUT_DECLARATION ||
          (!value.valid &&
           (value.value != 0u || value.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX)) ||
          (value.valid && value.kind == D9C_COMMAND_CHUNK_VERTEX_INPUT_FVF &&
           value.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX)) [[unlikely]] {
        return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                       sectionIndex);
      }
      break;
    }
    case D9C_COMMAND_CHUNK_SECTION_INDEX_BUFFER: {
      D9CCommandChunkWireIndexBinding value;
      std::memcpy(&value, data, sizeof(value));
      if (!checkHandle(value.handleIndex, D9C_CHUNK_HANDLE_KIND_BUFFER)) [[unlikely]] {
        return failure(
            CommandChunkValidationStatus::InvalidHandleReference, recordIndex, sectionIndex,
            value.handleIndex,
            static_cast<std::uint32_t>(desc.payloadOffset +
                                       offsetof(D9CCommandChunkWireIndexBinding, handleIndex)));
      }
      if (!isBoolean(value.valid) ||
          (!value.valid && value.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX)) [[unlikely]] {
        return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                       sectionIndex);
      }
      break;
    }
    case D9C_COMMAND_CHUNK_SECTION_RENDER_TARGET: {
      for (std::uint32_t i = 0u; i < desc.count; ++i) {
        const std::size_t elemOff =
            static_cast<std::size_t>(i) * sizeof(D9CCommandChunkWireRenderTargetBinding);
        D9CCommandChunkWireRenderTargetBinding value;
        std::memcpy(&value, data + elemOff, sizeof(value));
        if (!checkHandle(value.handleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE)) [[unlikely]] {
          return failure(CommandChunkValidationStatus::InvalidHandleReference, recordIndex,
                         sectionIndex, value.handleIndex,
                         static_cast<std::uint32_t>(
                             desc.payloadOffset + elemOff +
                             offsetof(D9CCommandChunkWireRenderTargetBinding, handleIndex)));
        }
        if (value.slot >= D9C_DRAW_PACKET_MAX_RENDER_TARGETS || !isBoolean(value.valid) ||
            value.reserved0 != 0u ||
            (!value.valid && value.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX) ||
            static_cast<std::int32_t>(value.slot) <= lastSlot) [[unlikely]] {
          return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                         sectionIndex);
        }
        lastSlot = static_cast<std::int32_t>(value.slot);
      }
      break;
    }
    case D9C_COMMAND_CHUNK_SECTION_DEPTH_STENCIL: {
      D9CCommandChunkWireDepthStencilBinding value;
      std::memcpy(&value, data, sizeof(value));
      if (!checkHandle(value.handleIndex, D9C_CHUNK_HANDLE_KIND_SURFACE)) [[unlikely]] {
        return failure(CommandChunkValidationStatus::InvalidHandleReference, recordIndex,
                       sectionIndex, value.handleIndex,
                       static_cast<std::uint32_t>(
                           desc.payloadOffset +
                           offsetof(D9CCommandChunkWireDepthStencilBinding, handleIndex)));
      }
      if (!isBoolean(value.valid) ||
          (!value.valid && value.handleIndex != D9C_COMMAND_CHUNK_NULL_HANDLE_INDEX)) [[unlikely]] {
        return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                       sectionIndex);
      }
      break;
    }
    case D9C_COMMAND_CHUNK_SECTION_CLIP_PLANE: {
      for (std::uint32_t i = 0u; i < desc.count; ++i) {
        D9CCommandChunkWireClipPlane value;
        std::memcpy(&value,
                    data + static_cast<std::size_t>(i) * sizeof(D9CCommandChunkWireClipPlane),
                    sizeof(value));
        if (value.slot >= 6u || value.reserved0 != 0u ||
            static_cast<std::int32_t>(value.slot) <= lastSlot) [[unlikely]] {
          return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                         sectionIndex);
        }
        lastSlot = static_cast<std::int32_t>(value.slot);
      }
      break;
    }
    case D9C_COMMAND_CHUNK_SECTION_LIGHT: {
      for (std::uint32_t i = 0u; i < desc.count; ++i) {
        D9CCommandChunkWireLight value;
        std::memcpy(&value, data + static_cast<std::size_t>(i) * sizeof(D9CCommandChunkWireLight),
                    sizeof(value));
        if (value.slot >= D9C_DRAW_PACKET_MAX_LIGHTS || value.reserved0 != 0u ||
            static_cast<std::int32_t>(value.slot) <= lastSlot) [[unlikely]] {
          return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                         sectionIndex);
        }
        lastSlot = static_cast<std::int32_t>(value.slot);
      }
      break;
    }
    case D9C_COMMAND_CHUNK_SECTION_LIGHT_ENABLE: {
      for (std::uint32_t i = 0u; i < desc.count; ++i) {
        D9CCommandChunkWireLightEnable value;
        std::memcpy(&value,
                    data + static_cast<std::size_t>(i) * sizeof(D9CCommandChunkWireLightEnable),
                    sizeof(value));
        if (value.slot >= D9C_DRAW_PACKET_MAX_LIGHTS || !isBoolean(value.enabled) ||
            static_cast<std::int32_t>(value.slot) <= lastSlot) [[unlikely]] {
          return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                         sectionIndex);
        }
        lastSlot = static_cast<std::int32_t>(value.slot);
      }
      break;
    }
    case D9C_COMMAND_CHUNK_SECTION_TRANSFORM: {
      for (std::uint32_t i = 0u; i < desc.count; ++i) {
        D9CDrawPacketTransform value;
        std::memcpy(&value, data + static_cast<std::size_t>(i) * sizeof(D9CDrawPacketTransform),
                    sizeof(value));
        if (value.reserved != 0u) [[unlikely]] {
          return failure(CommandChunkValidationStatus::NonZeroReserved, recordIndex, sectionIndex);
        }
      }
      break;
    }
    case D9C_COMMAND_CHUNK_SECTION_UMA_CONST_BANK: {
      for (std::uint32_t i = 0u; i < desc.count; ++i) {
        D9CCommandChunkWireUmaConstBank value;
        std::memcpy(&value,
                    data + static_cast<std::size_t>(i) * sizeof(D9CCommandChunkWireUmaConstBank),
                    sizeof(value));
        if (value.reserved != 0u) [[unlikely]] {
          return failure(CommandChunkValidationStatus::NonZeroReserved, recordIndex, sectionIndex);
        }
        if (!umaBankValid(value.stage, value.bank, value.regCount) ||
            (value.ringCursor & (kUmaConstRingAlign - 1u)) != 0u) [[unlikely]] {
          return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex,
                         sectionIndex);
        }
      }
      break;
    }
    default:
      break;
  }
  return CommandChunkValidationResult{.status = CommandChunkValidationStatus::Valid};
}

CommandChunkValidationResult validateSparseRecord(
    std::span<const std::byte> payload, std::uint32_t recordIndex,
    const D9CCommandChunkWireRecordHeader& record,
    std::span<const D9CCommandChunkWireHandleEntry> handles,
    CommandChunkValidationScratch& scratch) {
  D9CCommandChunkWireDrawHeader draw{};
  if (!load(payload, 0u, draw) || draw.reserved0 != 0u || draw.flags != 0u) {
    return failure(CommandChunkValidationStatus::InvalidDrawHeader, recordIndex);
  }

  const bool isApply = record.type == D9C_COMMAND_RECORD_APPLY_STATE;
  std::uint64_t primitiveElements = 0u;
  if (isApply) {
    if (draw.primitiveType != 0u || draw.baseVertex != 0 || draw.minVertex != 0u ||
        draw.numVertices != 0u || draw.startVertex != 0u || draw.startIndex != 0u ||
        draw.primitiveCount != 0u || draw.stride != 0u || draw.indexFormat != 0u) {
      return failure(CommandChunkValidationStatus::InvalidDrawHeader, recordIndex);
    }
  } else {
    if (!primitiveElementCount(draw.primitiveType, draw.primitiveCount, primitiveElements)) {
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
    if (record.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
        record.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
      return failure(CommandChunkValidationStatus::InvalidUpData, recordIndex);
    }
    return CommandChunkValidationResult{.status = CommandChunkValidationStatus::Valid};
  }

  const std::uint64_t tableBytes =
      static_cast<std::uint64_t>(draw.sectionCount) * sizeof(D9CCommandChunkWireSectionDesc);
  const std::uint64_t tableEnd = static_cast<std::uint64_t>(draw.sectionTableOffset) + tableBytes;
  const std::uint64_t expectedPayloadStart = (tableEnd + 3ull) & ~3ull;
  if (draw.sectionTableOffset != sizeof(draw) ||
      draw.sectionPayloadOffset != expectedPayloadStart ||
      !rangeValid(payload.size(), draw.sectionTableOffset, tableBytes) ||
      !rangeValid(payload.size(), draw.sectionPayloadOffset, 0u) ||
      !pointerAligned(payload.data(), draw.sectionTableOffset,
                      alignof(D9CCommandChunkWireSectionDesc))) {
    return failure(CommandChunkValidationStatus::InvalidSectionTable, recordIndex);
  }
  if (tableEnd != draw.sectionPayloadOffset &&
      !zeroBytes(payload, tableEnd, draw.sectionPayloadOffset)) [[unlikely]] {
    return failure(CommandChunkValidationStatus::NonZeroPadding, recordIndex, kNoIndex, kNoIndex,
                   static_cast<std::uint32_t>(tableEnd));
  }

  const std::span<const D9CCommandChunkWireSectionDesc> sections{
      reinterpret_cast<const D9CCommandChunkWireSectionDesc*>(payload.data() +
                                                              draw.sectionTableOffset),
      draw.sectionCount};
  std::uint64_t expectedSectionOffset = draw.sectionPayloadOffset;
  std::uint16_t previousKind = 0u;
  bool sawUpIndex = false;
  bool sawUpVertex = false;
  std::uint32_t upIndexBytes = 0u;
  std::uint32_t upVertexBytes = 0u;

  for (std::uint32_t i = 0u; i < sections.size(); ++i) {
    const auto& desc = sections[i];
    const auto* rule = sectionRule(desc.kind);
    if (!rule || desc.kind <= previousKind) [[unlikely]] {
      return failure(CommandChunkValidationStatus::InvalidSectionOrder, recordIndex, i);
    }
    previousKind = desc.kind;
    if (desc.elementSize != rule->elementSize || desc.count == 0u || desc.count > rule->maxCount ||
        ((rule->ruleFlags & SectionRuleSingle) != 0u && desc.count != 1u)) [[unlikely]] {
      return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex, i);
    }

    const std::uint64_t expectedBytes = static_cast<std::uint64_t>(desc.count) * desc.elementSize +
                                        ((rule->ruleFlags & SectionRuleConstantRange) != 0u
                                             ? sizeof(D9CCommandChunkWireConstantRange)
                                             : 0u);
    if (desc.byteSize != expectedBytes) [[unlikely]] {
      return failure(CommandChunkValidationStatus::InvalidSectionSchema, recordIndex, i);
    }

    std::uint64_t alignedOffset = 0u;
    std::uint64_t sectionEnd = 0u;
    if (!alignUp(expectedSectionOffset, rule->payloadAlignment, alignedOffset) ||
        desc.payloadOffset != alignedOffset ||
        !rangeValid(payload.size(), desc.payloadOffset, desc.byteSize) ||
        !pointerAligned(payload.data(), desc.payloadOffset, rule->payloadAlignment) ||
        !checkedAdd(desc.payloadOffset, desc.byteSize, sectionEnd)) [[unlikely]] {
      return failure(CommandChunkValidationStatus::InvalidSectionRange, recordIndex, i);
    }
    if (expectedSectionOffset != alignedOffset &&
        !zeroBytes(payload, expectedSectionOffset, alignedOffset)) [[unlikely]] {
      return failure(CommandChunkValidationStatus::NonZeroPadding, recordIndex, i, kNoIndex,
                     static_cast<std::uint32_t>(expectedSectionOffset));
    }

    const auto bytes = payload.subspan(desc.payloadOffset, desc.byteSize);
    if ((rule->ruleFlags & SectionRuleConstantRange) != 0u) {
      D9CCommandChunkWireConstantRange range;
      std::memcpy(&range, bytes.data(), sizeof(range));
      const auto limit = constantSectionLimit(desc.kind);
      if (range.registerCount != desc.count ||
          static_cast<std::uint64_t>(range.startRegister) + range.registerCount > limit)
          [[unlikely]] {
        return failure(CommandChunkValidationStatus::InvalidConstantRange, recordIndex, i);
      }
    } else if ((kValidatedSectionKindMask & (1u << desc.kind)) != 0u) {
      const auto elementResult =
          validateSectionElements(desc, bytes, recordIndex, i, record, handles, scratch);
      if (!elementResult.valid()) [[unlikely]] {
        return elementResult;
      }
    }

    if (desc.kind >= D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA) [[unlikely]] {
      if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_INDEX_DATA) {
        sawUpIndex = true;
        upIndexBytes = desc.byteSize;
      } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UP_VERTEX_DATA) {
        sawUpVertex = true;
        upVertexBytes = desc.byteSize;
      } else if (desc.kind == D9C_COMMAND_CHUNK_SECTION_UMA_UP) {
        D9CCommandChunkWireUmaUp up{};
        if (sawUpIndex || sawUpVertex || !load(bytes, 0u, up) ||
            !umaUpLayout(up.vertexBytes, up.indexBytes)
                 .fits(up.ringCursor, kUmaConstRingDefaultCapacity)) {
          return failure(CommandChunkValidationStatus::InvalidUpData, recordIndex, i);
        }
        sawUpVertex = true;
        sawUpIndex = up.indexBytes != 0u;
        upVertexBytes = up.vertexBytes;
        upIndexBytes = up.indexBytes;
      }
    }
    expectedSectionOffset = sectionEnd;
  }

  if (expectedSectionOffset != payload.size()) {
    return failure(CommandChunkValidationStatus::NonCanonicalPayloadLayout, recordIndex);
  }

  std::uint64_t expectedBytes = 0u;
  if (record.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP) {
    if (sawUpIndex || !sawUpVertex || !checkedMul(primitiveElements, draw.stride, expectedBytes) ||
        expectedBytes != upVertexBytes) {
      return failure(CommandChunkValidationStatus::InvalidUpData, recordIndex);
    }
  } else if (record.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP) {
    const auto indexSize = draw.indexFormat == 102u ? 4u : 2u;
    if (!sawUpIndex || !sawUpVertex || !checkedMul(primitiveElements, indexSize, expectedBytes) ||
        expectedBytes != upIndexBytes ||
        !checkedMul(std::uint64_t{draw.minVertex} + draw.numVertices, draw.stride, expectedBytes) ||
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
  if (header.handleCount != 0u) {
    std::memset(scratch.referencedHandles.data(), 0, header.handleCount);
  }
  scratch.sharedHandles = sharedHandles;
  for (std::uint32_t i = 0u; i < candidate.handles.size(); ++i) {
    const auto& handle = candidate.handles[i];
    if (handle.kind > D9C_CHUNK_HANDLE_KIND_QUERY || handle.generation == 0u ||
        handle.objectId == 0u) [[unlikely]] {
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
        const auto& left = candidate.handles[a];
        for (std::uint32_t b = a + 1u; b < handleEnd; ++b) {
          const auto& right = candidate.handles[b];
          if (left.objectId == right.objectId && left.kind == right.kind &&
              left.generation == right.generation) [[unlikely]]
            return failure(CommandChunkValidationStatus::InvalidHandleEntry, i, kNoIndex, b);
        }
      }
    } else if (record.handleCount > 8u) {
      constexpr std::uint32_t kStackSlots = 128u;
      std::array<std::uint32_t, kStackSlots> stackTable;
      std::vector<std::uint32_t> heapTable;
      const std::uint32_t cap = std::bit_ceil(record.handleCount * 2u);
      const std::uint32_t mask = cap - 1u;
      std::uint32_t* table = stackTable.data();
      if (cap > kStackSlots) {
        heapTable.assign(cap, kNoIndex);
        table = heapTable.data();
      } else {
        std::memset(table, 0xff, static_cast<std::size_t>(cap) * sizeof(std::uint32_t));
      }
      for (std::uint32_t b = record.firstHandle; b < handleEnd; ++b) {
        const auto& h = candidate.handles[b];
        std::uint64_t key = (static_cast<std::uint64_t>(h.objectId) * 11400714819323198485ull) ^
                            (static_cast<std::uint64_t>(h.generation) * 0x9e3779b97f4a7c15ull) ^
                            h.kind;
        std::uint32_t slot = static_cast<std::uint32_t>((key ^ (key >> 32)) & mask);
        while (table[slot] != kNoIndex) {
          const auto& prev = candidate.handles[table[slot]];
          if (prev.objectId == h.objectId && prev.kind == h.kind && prev.generation == h.generation)
              [[unlikely]] {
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
                        rule->payloadAlignment)) [[unlikely]]
      return failure(CommandChunkValidationStatus::NonCanonicalPayloadLayout, i);
    if (expectedPayloadEnd != alignedPayloadOffset &&
        !zeroBytes(candidate.payloadArena, expectedPayloadEnd, alignedPayloadOffset)) [[unlikely]]
      return failure(CommandChunkValidationStatus::NonZeroPadding, i, kNoIndex, kNoIndex,
                     static_cast<std::uint32_t>(expectedPayloadEnd));
    expectedPayloadEnd = payloadEndForRecord;
    const bool isSparseRule = (rule->ruleFlags & RecordRuleSparseState) != 0u;
    if (!isSparseRule || validateSparseSections) {
      const auto recordPayload =
          candidate.payloadArena.subspan(record.payloadOffset, record.payloadSize);
      const auto recordResult =
          isSparseRule
              ? validateSparseRecord(recordPayload, i, record, candidate.handles, scratch)
              : validateFixedRecord(recordPayload, i, record, *rule, candidate.handles, scratch);
      if (!recordResult.valid()) [[unlikely]]
        return recordResult;
      if (!sharedHandles) {
        for (std::uint32_t handle = record.firstHandle; handle < handleEnd; ++handle) {
          if (scratch.referencedHandles[handle] == 0u) [[unlikely]]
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
  if ((recordEnd != header.handleTableOffset &&
       !zeroBytes(blob, recordEnd, header.handleTableOffset)) ||
      (handleEnd != header.payloadArenaOffset &&
       !zeroBytes(blob, handleEnd, header.payloadArenaOffset))) {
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

  // Delegate all record/handle/payload semantics to validateCanonicalRegions;
  // the contiguous envelope above contributes only physical blob geometry and
  // padding checks.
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
  constexpr std::uint32_t kPayloadFirstRecordAlign = static_cast<std::uint32_t>(
      std::max(alignof(D9CCommandChunkWireRecordHeader),
               alignof(D9CCommandChunkWireHandleEntry)));
  static_assert(sizeof(D9CCommandChunkWireRecordHeader) %
                    alignof(D9CCommandChunkWireHandleEntry) ==
                0u,
                "payload-first handle table alignment relies on record header size multiple");
  std::uint64_t payloadEnd = 0u;
  std::uint64_t expectedRecordOffset = 0u;
  std::uint64_t recordBytes = 0u;
  std::uint64_t handleBytes = 0u;
  std::uint64_t recordEnd = 0u;
  std::uint64_t blobEnd = 0u;
  if (header.payloadArenaOffset != kPayloadFirstOffset ||
      !checkedAdd(header.payloadArenaOffset, header.payloadArenaSize, payloadEnd) ||
      !alignUp(payloadEnd, kPayloadFirstRecordAlign, expectedRecordOffset) ||
      !checkedMul(header.recordCount, header.recordHeaderSize, recordBytes) ||
      !checkedMul(header.handleCount, header.handleEntrySize, handleBytes) ||
      header.recordTableOffset != expectedRecordOffset ||
      !checkedAdd(header.recordTableOffset, recordBytes, recordEnd) ||
      header.handleTableOffset != recordEnd ||
      !checkedAdd(header.handleTableOffset, handleBytes, blobEnd) || blobEnd != blob.size() ||
      (sizeof(header) != header.payloadArenaOffset &&
       !zeroBytes(blob, sizeof(header), header.payloadArenaOffset)) ||
      (payloadEnd != header.recordTableOffset &&
       !zeroBytes(blob, payloadEnd, header.recordTableOffset))) {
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
    const auto* rule = recordRule(rec.type);
    const bool isUpDraw = rec.type == D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP ||
                          rec.type == D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP;
    if (!rule || rec.payloadOffset > header.payloadArenaSize ||
        rec.payloadSize < rule->fixedPayloadSize ||
        rec.payloadSize > header.payloadArenaSize - rec.payloadOffset ||
        (!isUpDraw && rec.type <= dxmt9::d3d9::generated::kFlatCodecMaxOpcode &&
         !dxmt9::d3d9::generated::validateFlatRecordHeader(
             rec.type, rec.payloadSize,
             dxmt9::d3d9::generated::flatPacketFrameBytes(header.payloadArenaSize -
                                                          rec.payloadOffset))) ||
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

}  // namespace dxmt9::d3d9
