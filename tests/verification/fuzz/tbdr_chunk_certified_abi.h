// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef DXMT9_EPHYRA_TBDR_CHUNK_CERTIFIED_ABI_H
#define DXMT9_EPHYRA_TBDR_CHUNK_CERTIFIED_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9TbdrChunkCommand {
  uint32_t mode;      // 0=dag, 1=reorder, 2=fusion, 3=ps_coord, 4=stage1_kernels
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
  };
  const Dxmt9TbdrChunkResult res =
      dxmt9_ephyra_tbdr_chunk_certified(commands, sizeof(commands) / sizeof(commands[0]));
  return (res.error == 0u && res.cases_checked == 5u && res.dag_certified == 1u &&
          res.reorder_certified == 1u && res.fusion_certified == 1u &&
          res.ps_coord_certified == 1u && res.stage1_kernel_checks >= 32u)
             ? 0
             : 1;
}
#endif

#endif  // DXMT9_EPHYRA_TBDR_CHUNK_CERTIFIED_ABI_H
