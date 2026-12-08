// SPDX-License-Identifier: MIT
#ifndef DXMT9_EPHYRA_BUFFER_RENAME_RING_ABI_H
#define DXMT9_EPHYRA_BUFFER_RENAME_RING_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9RenameCommand {
  uint32_t op;
  uint32_t buf;
  uint32_t offset;
  uint32_t size;
  uint32_t val;
  uint32_t reserved;
} Dxmt9RenameCommand;

typedef struct Dxmt9RenameResult {
  uint64_t steps;
  uint64_t staged_nooverwrite;
  uint64_t staged_discard;
  uint64_t coalesced_uploads;
  uint64_t hazard_seals;
  uint64_t active_idle_rotations;
  uint64_t reused_idle_rotations;
  uint64_t fresh_allocations;
  uint64_t draws_checked;
  uint64_t warm_heap_allocs;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9RenameResult;

Dxmt9RenameResult dxmt9_ephyra_buffer_rename_ring(
    const Dxmt9RenameCommand* commands, size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9RenameCommand commands[] = {
      {1u, 0u, 0u, 4u, 0x11u, 0u},  // DISCARD buf0 [0..4) = 0x11
      {0u, 0u, 4u, 4u, 0x22u, 0u},  // adjacent NOOVERWRITE [4..8) = 0x22 (coalesces!)
      {2u, 0u, 0u, 8u, 0u, 0u},     // Draw [0..8)
      {1u, 0u, 0u, 4u, 0x33u, 0u},  // DISCARD buf0 -> forces hazard seal + fresh rotation!
      {2u, 0u, 0u, 4u, 0u, 0u},     // Draw [0..4)
      {3u, 0u, 0u, 0u, 0u, 0u},     // CommitChunk
      {4u, 0u, 0u, 0u, 4u, 0u},     // GpuComplete
  };
  const Dxmt9RenameResult res = dxmt9_ephyra_buffer_rename_ring(
      commands, sizeof(commands) / sizeof(commands[0]));
  return (res.error == 0u && res.coalesced_uploads == 1u &&
          res.hazard_seals == 1u && res.fresh_allocations >= 1u &&
          res.draws_checked == 2u && res.warm_heap_allocs == 0u)
             ? 0
             : 1;
}
#endif

#endif // DXMT9_EPHYRA_BUFFER_RENAME_RING_ABI_H
