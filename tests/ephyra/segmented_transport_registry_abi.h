// SPDX-License-Identifier: MIT
#ifndef DXMT9_EPHYRA_SEGMENTED_TRANSPORT_REGISTRY_ABI_H
#define DXMT9_EPHYRA_SEGMENTED_TRANSPORT_REGISTRY_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9WireRegistryCommand {
  uint32_t op;
  uint32_t slot;
  uint32_t kind;
  uint32_t mutate_mode;
  uint32_t value;
} Dxmt9WireRegistryCommand;

typedef struct Dxmt9WireRegistryResult {
  uint64_t steps;
  uint64_t inserts;
  uint64_t erases;
  uint64_t retains;
  uint64_t snapshots;
  uint64_t aba_rejects;
  uint64_t reentrant_guards;
  uint64_t segmented_valid;
  uint64_t segmented_rejected;
  uint64_t slot_table_appends;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9WireRegistryResult;

Dxmt9WireRegistryResult dxmt9_ephyra_segmented_transport_registry(
    const Dxmt9WireRegistryCommand* commands, size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9WireRegistryCommand commands[] = {
      {0u, 0u, 2u, 0u, 11u},  // Insert BUFFER at slot 0
      {0u, 1u, 0u, 0u, 22u},  // Insert TEXTURE at slot 1
      {2u, 0u, 2u, 1u, 0u},   // Resolve + Retain (testing non-reentrant guard!)
      {3u, 0u, 2u, 0u, 8u},   // Snapshot kind=BUFFER
      {1u, 0u, 2u, 0u, 0u},   // Erase slot 0 -> verifies ABA rejection on stale id
      {4u, 0u, 0u, 0u, 7u},   // Valid SegmentedTransportV1 chunk validate + import
      {4u, 0u, 0u, 2u, 7u},   // Invalid mutated SegmentedTransportV1 -> cleanly rejected
      {5u, 0u, 0u, 0u, 99u},  // SegmentedImmutableSlotTable append + lookup
  };
  const Dxmt9WireRegistryResult res =
      dxmt9_ephyra_segmented_transport_registry(
          commands, sizeof(commands) / sizeof(commands[0]));
  return (res.error == 0u && res.inserts == 2u && res.erases == 1u &&
          res.aba_rejects >= 1u && res.reentrant_guards >= 1u &&
          res.segmented_valid >= 1u && res.segmented_rejected >= 1u &&
          res.slot_table_appends >= 1u)
             ? 0
             : 1;
}
#endif

#endif  // DXMT9_EPHYRA_SEGMENTED_TRANSPORT_REGISTRY_ABI_H
