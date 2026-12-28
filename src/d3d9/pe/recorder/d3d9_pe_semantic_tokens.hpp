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

// One row per production PE command-record producer, forward-generated from
// formal/specs/pe_tables.toml alongside PeRecorderSemanticProjectionTable.tla.
enum class PeSemanticProducerKind : std::uint8_t {
#define DXMT9_PE_SEMANTIC_PRODUCER_ENTRY(Name, RecordType, Category) Name,
#include "pe/generated/d3d9_pe_semantic_producer_table.generated.inc"
#undef DXMT9_PE_SEMANTIC_PRODUCER_ENTRY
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
#define DXMT9_PE_SEMANTIC_PRODUCER_ENTRY(Name, RecordType, Category)                              \
  PeSemanticProducerPolicyRow{PeSemanticProducerKind::Name, PeSemanticProducerCategory::Category, \
                              RecordType},
#include "pe/generated/d3d9_pe_semantic_producer_table.generated.inc"
#undef DXMT9_PE_SEMANTIC_PRODUCER_ENTRY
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
