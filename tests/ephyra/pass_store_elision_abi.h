// SPDX-License-Identifier: MIT
#ifndef DXMT9_EPHYRA_PASS_STORE_ELISION_ABI_H
#define DXMT9_EPHYRA_PASS_STORE_ELISION_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9ElisionCommand {
  uint32_t op;
  uint32_t ds;
  uint32_t aspects;
  uint32_t rect_count;
  uint32_t scissor_en;
  uint32_t full_clip;
  uint32_t value;
  uint32_t aux;
} Dxmt9ElisionCommand;

typedef struct Dxmt9ElisionResult {
  uint64_t steps;
  uint64_t chunks;
  uint64_t passes;
  uint64_t draws;
  uint64_t eager_depth_discards;
  uint64_t eager_stencil_discards;
  uint64_t partial_kept;
  uint64_t boundary_kept;
  uint64_t warm_heap_allocs;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9ElisionResult;

Dxmt9ElisionResult dxmt9_ephyra_pass_store_elision(const Dxmt9ElisionCommand* commands,
                                                   size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9ElisionCommand commands[] = {
      {0u, 1u, 0u, 0u, 0u, 1u, 0u, 1u},     // Bind RT1, DS1
      {1u, 1u, 0u, 0u, 0u, 1u, 0x11u, 0u},  // Draw1 (opens pass -> lookahead sees full Clear!)
      {3u, 0u, 0u, 0u, 0u, 0u, 0u, 0u},     // ConstUpload (safe inside lookahead)
      {2u, 1u, 6u, 0u, 0u, 1u, 0x22u, 0u},  // Full Clear Depth+Stencil DS1
      {1u, 1u, 0u, 0u, 0u, 1u, 0x33u, 0u},  // Draw2 before chunk end -> must NOT discard!
      {7u, 0u, 0u, 0u, 0u, 0u, 0u, 0u},     // CommitChunk
  };
  const Dxmt9ElisionResult res =
      dxmt9_ephyra_pass_store_elision(commands, sizeof(commands) / sizeof(commands[0]));
  return (res.error == 0u && res.eager_depth_discards == 1u && res.eager_stencil_discards == 1u &&
          res.boundary_kept >= 1u && res.warm_heap_allocs == 0u)
             ? 0
             : 1;
}
#endif

#endif  // DXMT9_EPHYRA_PASS_STORE_ELISION_ABI_H
