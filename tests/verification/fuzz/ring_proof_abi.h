// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef DXMT9_EPHYRA_RING_PROOF_ABI_H
#define DXMT9_EPHYRA_RING_PROOF_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9RingProofCommand {
  uint32_t op;
  uint32_t a;
  uint32_t b;
  uint32_t c;
  uint32_t d;
  uint32_t reserved;
} Dxmt9RingProofCommand;

typedef struct Dxmt9RingProofResult {
  uint64_t steps;
  uint64_t cmd_publishes;
  uint64_t cmd_adopts;
  uint64_t cmd_finishes;
  uint64_t cmd_failstop_blocks;
  uint64_t upl_allocs;
  uint64_t upl_wraps;
  uint64_t upl_deferred_holdbacks;
  uint64_t upl_deferred_catchups;
  uint64_t uma_allocs;
  uint64_t uma_up_checks;
  uint64_t bump_finds;
  uint64_t bump_reused_merges;
  uint64_t bump_pool_checks;
  uint64_t ren_rotations;
  uint64_t ren_trims;
  uint64_t ren_packed_plans;
  uint64_t warm_heap_allocs;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9RingProofResult;

Dxmt9RingProofResult dxmt9_ephyra_ring_proof(const Dxmt9RingProofCommand* commands, size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9RingProofCommand commands[] = {
      {0u, 4u, 0u, 0u, 0u, 0u},         // CMD_INIT slotCount=4
      {1u, 0u, 0u, 0u, 0u, 0u},         // CMD_PUBLISH
      {2u, 0u, 0u, 0u, 0u, 0u},         // CMD_ADOPT
      {3u, 0u, 0u, 0u, 0u, 0u},         // CMD_FINISH
      {4u, 0u, 0u, 0u, 0u, 0u},         // CMD_FLUSH
      {4u, 1u, 0u, 0u, 0u, 0u},         // CMD_ACK
      {5u, 0u, 0u, 0u, 0u, 0u},         // CMD_FAILSTOP
      {1u, 0u, 0u, 0u, 0u, 0u},         // CMD_PUBLISH (blocked by fail-stop)
      {10u, 40000u, 1u, 0u, 0u, 0u},    // UPL_ALLOC deferred
      {10u, 30000u, 0u, 0u, 0u, 0u},    // UPL_ALLOC non-deferred (wraps!)
      {11u, 0u, 0u, 0u, 0u, 0u},        // UPL_COMPLETE_NONDEF (held back)
      {12u, 0u, 0u, 0u, 0u, 0u},        // UPL_COMPLETE_DEF (catches up)
      {20u, 512u, 300u, 128u, 0u, 0u},  // UMA_ALLOC + UP + bank check
      {21u, 2u, 0u, 0u, 0u, 0u},        // UMA_GPU_COMPLETE
      {30u, 1024u, 256u, 0u, 0u, 0u},   // BUMP_ALLOC_AND_NOTE
      {31u, 1048576u, 0u, 2u, 0u, 0u},  // BUMP_GROW_AND_POOL
      {40u, 0u, 0u, 0u, 0u, 0u},        // REN_ROTATE
      {40u, 3u, 0u, 0u, 0u, 0u},        // REN_TRIM
      {41u, 1024u, 8u, 65536u, 0u, 0u}  // REN_PACKED_PLAN
  };
  const Dxmt9RingProofResult res =
      dxmt9_ephyra_ring_proof(commands, sizeof(commands) / sizeof(commands[0]));
  return (res.error == 0u && res.cmd_publishes == 1u && res.cmd_adopts == 1u &&
          res.cmd_finishes == 1u && res.cmd_failstop_blocks == 1u && res.upl_allocs >= 1u &&
          res.uma_allocs == 1u && res.bump_finds == 1u && res.ren_rotations == 1u &&
          res.ren_packed_plans == 1u && res.warm_heap_allocs == 0u)
             ? 0
             : 1;
}
#endif

#endif  // DXMT9_EPHYRA_RING_PROOF_ABI_H
