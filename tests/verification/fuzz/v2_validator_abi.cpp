// SPDX-License-Identifier: LGPL-2.1-or-later
#include "v2_validator_abi.h"
#include "provider/wire/device_c_chunk_validate.hpp"

extern "C" Dxmt9EphyraResult dxmt9_ephyra_v2_validator(const uint8_t* bytes, size_t size,
                                                       uint32_t version, uint32_t record_count,
                                                       uint32_t handle_count) {
  using namespace dxmt9::d3d9;
  ImportedChunkView view{};
  CommandChunkValidationScratch scratch;
  // Null with nonzero size is a caller contract error, never form that span.
  if (!bytes && size != 0u) {
    return {0u, UINT32_MAX, 1u, 0u, 0u};
  }
  const CommandChunkEnvelope envelope{
      .version = version, .recordCount = record_count, .handleCount = handle_count};
  const auto result = validateCommandChunk({reinterpret_cast<const std::byte*>(bytes), size},
                                           envelope, &view, scratch);
  const bool unpublished = view.header.version == 0u && view.records.empty() &&
                           view.handles.empty() && view.payloadArena.empty();
  // No production instrumentation is added. This is an input-size work metric,
  // not evidence of a linear runtime bound (production has pairwise dedup).
  return {result.valid() ? 1u : 0u, static_cast<uint32_t>(result.status),
          (result.valid() || unpublished) ? 1u : 0u, 0u, static_cast<uint64_t>(size) + 1u};
}
