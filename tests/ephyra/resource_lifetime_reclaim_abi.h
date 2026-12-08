// SPDX-License-Identifier: MIT
#ifndef DXMT9_EPHYRA_RESOURCE_LIFETIME_RECLAIM_ABI_H
#define DXMT9_EPHYRA_RESOURCE_LIFETIME_RECLAIM_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9ResourceLifetimeCommand {
  uint32_t op;
  uint32_t slot;
  uint32_t size;
  uint32_t flags;
} Dxmt9ResourceLifetimeCommand;

typedef struct Dxmt9ResourceLifetimeResult {
  uint64_t steps;
  uint64_t marks;
  uint64_t reclaims;
  uint64_t pool_hits;
  uint64_t pool_misses;
  uint64_t pool_evictions;
  uint64_t init_checks;
  uint64_t warm_heap_allocs;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9ResourceLifetimeResult;

Dxmt9ResourceLifetimeResult dxmt9_ephyra_resource_lifetime_reclaim(
    const Dxmt9ResourceLifetimeCommand* commands, size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9ResourceLifetimeCommand commands[] = {
      {0u, 0u, 0u, 3u},           // Stage initializer upload + retained ref -> safe
      {1u, 0u, 5u, 0u},           // Mark stamp seqId += 5
      {2u, 0u, 0u, 1u},           // Request destroyPending & retire initializer upload
      {4u, 0u, 1u, 0u},           // Try reclaim before completedSeqId catches up -> denied
      {3u, 0u, 6u, 0u},           // Advance GPU completedSeqId -> canReclaimRecord true!
      {4u, 0u, 0u, 0u},           // Reclaim slot 0
      {5u, 0u, 100000u, 0u},      // Release 128KiB block into Low4GBBlockPool
      {6u, 0u, 96000u, 0u},       // Acquire 128KiB bucket -> hit!
  };
  const Dxmt9ResourceLifetimeResult res =
      dxmt9_ephyra_resource_lifetime_reclaim(
          commands, sizeof(commands) / sizeof(commands[0]));
  return (res.error == 0u && res.reclaims == 1u && res.pool_hits == 1u &&
          res.warm_heap_allocs == 0u)
             ? 0
             : 1;
}
#endif

#endif  // DXMT9_EPHYRA_RESOURCE_LIFETIME_RECLAIM_ABI_H
