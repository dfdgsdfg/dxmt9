#pragma once

#include "dxmt9/device_c.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <type_traits>

namespace dxmt9::d3d9::pe {

// One row per production PE command-record producer. Keep the six constant
// kinds and the two UP forms distinct: equal payload sizes are not semantic
// identity. This table is also the source for the generated TLA family table.
#define DXMT9_PE_SEMANTIC_PRODUCER_TABLE(X)                                           \
  X(DrawPrimitive, D9C_COMMAND_RECORD_DRAW_PRIMITIVE, Draw)                           \
  X(DrawIndexedPrimitive, D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE, Draw)            \
  X(DrawPrimitiveUp, D9C_COMMAND_RECORD_DRAW_PRIMITIVE_UP, DrawUp)                    \
  X(DrawIndexedPrimitiveUp, D9C_COMMAND_RECORD_DRAW_INDEXED_PRIMITIVE_UP, DrawUp)     \
  X(ApplyState, D9C_COMMAND_RECORD_APPLY_STATE, StateBlock)                           \
  X(VsFloatConstant, D9C_COMMAND_RECORD_SET_VS_CONST_F, Constant)                     \
  X(VsIntConstant, D9C_COMMAND_RECORD_SET_VS_CONST_I, Constant)                       \
  X(VsBoolConstant, D9C_COMMAND_RECORD_SET_VS_CONST_B, Constant)                      \
  X(PsFloatConstant, D9C_COMMAND_RECORD_SET_PS_CONST_F, Constant)                     \
  X(PsIntConstant, D9C_COMMAND_RECORD_SET_PS_CONST_I, Constant)                       \
  X(PsBoolConstant, D9C_COMMAND_RECORD_SET_PS_CONST_B, Constant)                      \
  X(Clear, D9C_COMMAND_RECORD_CLEAR, Copy)                                            \
  X(StretchRect, D9C_COMMAND_RECORD_STRETCH_RECT, Copy)                               \
  X(ColorFill, D9C_COMMAND_RECORD_COLOR_FILL, Copy)                                   \
  X(UpdateTexture, D9C_COMMAND_RECORD_UPDATE_TEXTURE, Update)                         \
  X(UpdateSurface, D9C_COMMAND_RECORD_UPDATE_SURFACE, Update)                         \
  X(QueryIssue, D9C_COMMAND_RECORD_QUERY_ISSUE, Query)                                \
  X(Readback, D9C_COMMAND_RECORD_READBACK, Readback)                                  \
  X(ReszDepthResolve, D9C_COMMAND_RECORD_RESZ_DEPTH_RESOLVE, Copy)                    \
  X(GenerateMipmaps, D9C_COMMAND_RECORD_GENERATE_MIPMAPS, Update)                     \
  X(Present, D9C_COMMAND_RECORD_PRESENT, Present)                                     \
  X(CommitSharedUploadRanges, D9C_COMMAND_RECORD_COMMIT_SHARED_UPLOAD_RANGES, Update) \
  X(UploadTextureSubresource, D9C_COMMAND_RECORD_UPLOAD_TEXTURE_SUBRESOURCE, Update)

enum class PeSemanticProducerKind : std::uint8_t {
#define DXMT9_PE_SEMANTIC_PRODUCER_ENUM(Name, RecordType, Category) Name,
  DXMT9_PE_SEMANTIC_PRODUCER_TABLE(DXMT9_PE_SEMANTIC_PRODUCER_ENUM)
#undef DXMT9_PE_SEMANTIC_PRODUCER_ENUM
      Count,
};

enum class PeSemanticProducerCategory : std::uint8_t {
  Draw,
  DrawUp,
  StateBlock,
  Constant,
  Copy,
  Update,
  Query,
  Readback,
  Present,
};

struct PeSemanticProducerPolicyRow {
  PeSemanticProducerKind kind;
  PeSemanticProducerCategory category;
  std::uint32_t recordType;
};

inline constexpr auto kPeSemanticProducerPolicyTable = std::array{
#define DXMT9_PE_SEMANTIC_PRODUCER_ROW(Name, RecordType, Category)                                \
  PeSemanticProducerPolicyRow{PeSemanticProducerKind::Name, PeSemanticProducerCategory::Category, \
                              RecordType},
    DXMT9_PE_SEMANTIC_PRODUCER_TABLE(DXMT9_PE_SEMANTIC_PRODUCER_ROW)
#undef DXMT9_PE_SEMANTIC_PRODUCER_ROW
};
static_assert(kPeSemanticProducerPolicyTable.size() ==
              static_cast<std::size_t>(PeSemanticProducerKind::Count));
static_assert(
    []() constexpr {
      for (std::size_t index = 0u; index < kPeSemanticProducerPolicyTable.size(); ++index) {
        if (kPeSemanticProducerPolicyTable[index].kind !=
            static_cast<PeSemanticProducerKind>(index)) {
          return false;
        }
        for (std::size_t other = index + 1u; other < kPeSemanticProducerPolicyTable.size();
             ++other) {
          if (kPeSemanticProducerPolicyTable[index].recordType ==
              kPeSemanticProducerPolicyTable[other].recordType) {
            return false;
          }
        }
      }
      return true;
    }(),
    "semantic producer table must cover every record type exactly once");

constexpr const PeSemanticProducerPolicyRow* peSemanticProducerPolicy(
    std::uint32_t recordType) noexcept {
  for (const auto& row : kPeSemanticProducerPolicyTable) {
    if (row.recordType == recordType) return &row;
  }
  return nullptr;
}

}  // namespace dxmt9::d3d9::pe
