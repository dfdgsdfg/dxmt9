// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef DXMT9_EPHYRA_TBDR_CHUNK_CERTIFIED_ABI_H
#define DXMT9_EPHYRA_TBDR_CHUNK_CERTIFIED_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9TbdrChunkCommand {
  uint32_t mode;      // 0=dag, 1=reorder, 2=fusion, 3=ps_coord, 4=stage1_kernels,
                      // 5=encode_state, 6=island_compose, 7=eager_fallback, 8=geom_align,
                      // 9=e2e_lowering
  uint32_t op_count;  // bounded per-mode operation count
  uint32_t flags;     // mode-specific flags
  uint32_t aux;       // mode-specific auxiliary parameter
  uint64_t seed;
} Dxmt9TbdrChunkCommand;

typedef struct Dxmt9TbdrChunkResult {
  uint64_t cases_checked;
  uint64_t dag_certified;
  uint64_t reorder_certified;
  uint64_t reorder_hoisted;
  uint64_t fusion_certified;
  uint64_t fusion_elided;
  uint64_t fusion_war_rejected;
  uint64_t ps_coord_certified;
  uint64_t ps_coord_proven;
  uint64_t ps_coord_disqualified;
  uint64_t stage1_kernel_checks;
  uint64_t encode_state_diffs;
  uint64_t island_compose_certified;
  uint64_t eager_fallback_certified;
  uint64_t geom_align_certified;
  uint64_t geom_align_accepted;
  uint64_t geom_align_rejected;
  uint64_t e2e_lowering_certified;
  uint64_t e2e_lowering_reordered;
  uint64_t e2e_lowering_fused;
  uint64_t e2e_lowering_elided;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9TbdrChunkResult;

Dxmt9TbdrChunkResult dxmt9_ephyra_tbdr_chunk_certified(const Dxmt9TbdrChunkCommand* commands,
                                                       size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9TbdrChunkCommand commands[] = {
      {0u, 8u, 1u, 0u, 101ull},
      {1u, 6u, 0u, 0u, 202ull},
      {2u, 3u, 0u, 0u, 303ull},
      {3u, 6u, 0u, 0u, 404ull},
      {4u, 32u, 0u, 0u, 505ull},
      {5u, 16u, 0u, 0u, 606ull},
      {6u, 6u, 1u, 0u, 707ull},
      {7u, 6u, 0u, 0u, 808ull},
      {8u, 4u, 0u, 0u, 909ull},
      {9u, 6u, 0x1fu, 0u, 1010ull},
  };
  const Dxmt9TbdrChunkResult res =
      dxmt9_ephyra_tbdr_chunk_certified(commands, sizeof(commands) / sizeof(commands[0]));
  return (res.error == 0u && res.cases_checked == 10u && res.dag_certified == 1u &&
          res.reorder_certified == 1u && res.fusion_certified == 1u &&
          res.ps_coord_certified == 1u && res.stage1_kernel_checks >= 32u &&
          res.encode_state_diffs >= 16u && res.island_compose_certified == 1u &&
          res.eager_fallback_certified == 1u && res.geom_align_certified == 1u &&
          res.e2e_lowering_certified == 1u)
             ? 0
             : 1;
}
#endif

#endif  // DXMT9_EPHYRA_TBDR_CHUNK_CERTIFIED_ABI_H
