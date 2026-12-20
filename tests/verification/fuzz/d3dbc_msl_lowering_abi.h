// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef DXMT9_EPHYRA_D3DBC_MSL_LOWERING_ABI_H
#define DXMT9_EPHYRA_D3DBC_MSL_LOWERING_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9ShaderLoweringCommand {
  uint32_t op;
  uint32_t stage;
  uint32_t major;
  uint32_t opcode_kind;
  uint32_t reg_index;
  uint32_t flags;
  uint64_t seed;
} Dxmt9ShaderLoweringCommand;

typedef struct Dxmt9ShaderLoweringResult {
  uint64_t steps;
  uint64_t vertex_translations;
  uint64_t fragment_translations;
  uint64_t paired_translations;
  uint64_t adversarial_inputs;
  uint64_t adversarial_rejected;
  uint64_t pso_slots_published;
  uint64_t max_msl_bytes;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9ShaderLoweringResult;

Dxmt9ShaderLoweringResult dxmt9_ephyra_run_d3dbc_msl(const Dxmt9ShaderLoweringCommand* commands,
                                                     size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9ShaderLoweringCommand commands[] = {
      {1u, 0u, 3u, 0u, 0u, 0u, 11ull},  // Translate SM3 VS
      {2u, 1u, 3u, 0u, 0u, 0u, 22ull},  // Translate SM3 PS + liveness
      {3u, 0u, 3u, 0u, 0u, 3u, 33ull},  // Paired VS+PS context translation + determinism
      {4u, 1u, 2u, 1u, 0u, 0u, 44ull},  // Adversarial malformed bytecode (safe reject / no UB)
      {5u, 0u, 0u, 0u, 0u, 0u, 55ull},  // DrawPsoIdentity + SegmentedImmutableSlotTable publish
      {0u, 0u, 0u, 0u, 0u, 0u, 0ull},   // Reset
  };
  const Dxmt9ShaderLoweringResult res =
      dxmt9_ephyra_run_d3dbc_msl(commands, sizeof(commands) / sizeof(commands[0]));
  return (res.error == 0u && res.vertex_translations >= 1u && res.fragment_translations >= 1u &&
          res.paired_translations >= 1u && res.pso_slots_published >= 1u && res.max_msl_bytes > 0u)
             ? 0
             : 1;
}
#endif

#endif  // DXMT9_EPHYRA_D3DBC_MSL_LOWERING_ABI_H
