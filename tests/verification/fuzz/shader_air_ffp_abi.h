// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef DXMT9_EPHYRA_SHADER_AIR_FFP_ABI_H
#define DXMT9_EPHYRA_SHADER_AIR_FFP_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9ShaderAirFfpCommand {
  uint32_t op;  // 0=scan+decode D3DBC, 1=FFP VS->SSA->AIR, 2=FFP PS->SSA->AIR
  uint32_t a;
  uint32_t b;
  uint32_t c;
  uint64_t seed;
} Dxmt9ShaderAirFfpCommand;

typedef struct Dxmt9ShaderAirFfpResult {
  uint64_t steps;
  uint64_t scan_valid;
  uint64_t scan_rejected;
  uint64_t decode_ok;
  uint64_t decode_rejected;
  uint64_t ffp_vs_lowered;
  uint64_t ffp_vs_air_emitted;
  uint64_t ffp_ps_lowered;
  uint64_t ffp_ps_air_emitted;
  uint64_t air_traces_emitted;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9ShaderAirFfpResult;

Dxmt9ShaderAirFfpResult dxmt9_ephyra_shader_air_ffp(const Dxmt9ShaderAirFfpCommand* commands,
                                                    size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9ShaderAirFfpCommand commands[] = {
      {0u, 0u, 0u, 0u, 101ull},  // valid VS bytecode with embedded 0xFFFFFFFF comment
      {0u, 1u, 0u, 0u, 202ull},  // malformed / runaway D3DBC
      {0u, 2u, 0u, 0u, 303ull},  // random adversarial D3DBC stream
      {1u, 1u, 0u, 0u, 404ull},  // FFP VS -> SSA -> AIR
      {1u, 2u, 1u, 1u, 505ull},  // FFP VS lighting+fog -> SSA -> AIR
      {2u, 1u, 0u, 0u, 606ull},  // FFP PS 1-stage -> SSA -> AIR
      {2u, 3u, 1u, 1u, 707ull},  // FFP PS multi-stage+alpha+fog -> SSA -> AIR
  };
  const Dxmt9ShaderAirFfpResult res =
      dxmt9_ephyra_shader_air_ffp(commands, sizeof(commands) / sizeof(commands[0]));
  return (res.error == 0u && res.scan_valid >= 1u && res.scan_rejected >= 1u &&
          res.ffp_vs_lowered >= 1u && res.ffp_vs_air_emitted >= 1u && res.ffp_ps_lowered >= 1u &&
          res.ffp_ps_air_emitted >= 1u && res.air_traces_emitted >= 1u)
             ? 0
             : 1;
}
#endif

#endif  // DXMT9_EPHYRA_SHADER_AIR_FFP_ABI_H
