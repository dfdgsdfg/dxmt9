/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef DXMT9_EPHYRA_D3D8_SHIM_ABI_H
#define DXMT9_EPHYRA_D3D8_SHIM_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9D3d8ShimCommand {
  uint32_t op;
  uint32_t a;
  uint32_t b;
  uint32_t c;
  uint32_t d;
  uint32_t seed;
} Dxmt9D3d8ShimCommand;

typedef struct Dxmt9D3d8ShimResult {
  uint64_t steps;
  uint64_t decl_valid;
  uint64_t decl_rejected;
  uint64_t shader_valid;
  uint64_t shader_rejected;
  uint64_t dcl_synthesized;
  uint64_t format_checked;
  uint64_t wrap_hits;
  uint64_t wrap_misses;
  uint64_t wrap_evictions;
  uint64_t sb_transitions;
  uint64_t const_replays;
  uint64_t warm_heap_allocs;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9D3d8ShimResult;

Dxmt9D3d8ShimResult dxmt9_ephyra_d3d8_shim(const Dxmt9D3d8ShimCommand* commands, size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
#include <stdio.h>

int main(void) {
  Dxmt9D3d8ShimCommand bad = {99u, 0u, 0u, 0u, 0u, 1u};
  Dxmt9D3d8ShimResult bad_res = dxmt9_ephyra_d3d8_shim(&bad, 1u);
  if (bad_res.error != 1u) {
    fprintf(stderr, "d3d8_shim smoke: expected error=1 for invalid op, got %u\n", bad_res.error);
    return 1;
  }

  Dxmt9D3d8ShimCommand seq[14] = {
      {0u, 3u, 1u, 1u, 0u, 0x12345u},  /* valid D3DVSD + DCL + shader */
      {1u, 8u, 0u, 0u, 0u, 0x22222u},  /* malformed offset overflow */
      {1u, 9u, 0u, 0u, 0u, 0x33333u},  /* malformed shader version */
      {2u, 0u, 0u, 0u, 0u, 0x44444u},  /* format overflow + state translate */
      {3u, 0u, 0u, 0u, 0u, 0u},        /* wrapper get (miss) */
      {3u, 0u, 0u, 0u, 0u, 0u},        /* wrapper get (hit) */
      {4u, 0u, 0u, 0u, 0u, 0u},        /* wrapper addref */
      {5u, 0u, 0u, 0u, 0u, 0u},        /* wrapper release */
      {5u, 0u, 0u, 0u, 0u, 0u},        /* wrapper release */
      {5u, 0u, 0u, 0u, 0u, 0u},        /* wrapper release (evict) */
      {6u, 0u, 0u, 2u, 0u, 0u},        /* create VS slot 0 with 2 const patches */
      {7u, 1u, 0u, 0u, 0u, 0u},        /* bind VS slot 0 (replay consts) */
      {9u, 2u, 0u, 1u, 0u, 0u},        /* createStateBlock(ALL, slot 0) */
      {11u, 0u, 0u, 0u, 0u, 0u},       /* reset */
  };
  Dxmt9D3d8ShimResult ok = dxmt9_ephyra_d3d8_shim(seq, 14u);
  if (ok.error != 0u || ok.steps != 14u || ok.warm_heap_allocs != 0u || ok.decl_valid == 0u ||
      ok.decl_rejected == 0u || ok.shader_valid == 0u || ok.shader_rejected == 0u ||
      ok.dcl_synthesized == 0u || ok.format_checked == 0u || ok.wrap_hits == 0u ||
      ok.wrap_misses == 0u || ok.wrap_evictions == 0u || ok.sb_transitions == 0u ||
      ok.const_replays != 2u) {
    fprintf(stderr,
            "d3d8_shim smoke failed: err=%u steps=%llu allocs=%llu dv=%llu dr=%llu sv=%llu sr=%llu "
            "dcl=%llu fmt=%llu wh=%llu wm=%llu we=%llu sb=%llu cr=%llu\n",
            ok.error, (unsigned long long)ok.steps, (unsigned long long)ok.warm_heap_allocs,
            (unsigned long long)ok.decl_valid, (unsigned long long)ok.decl_rejected,
            (unsigned long long)ok.shader_valid, (unsigned long long)ok.shader_rejected,
            (unsigned long long)ok.dcl_synthesized, (unsigned long long)ok.format_checked,
            (unsigned long long)ok.wrap_hits, (unsigned long long)ok.wrap_misses,
            (unsigned long long)ok.wrap_evictions, (unsigned long long)ok.sb_transitions,
            (unsigned long long)ok.const_replays);
    return 1;
  }
  return 0;
}
#endif

#endif /* DXMT9_EPHYRA_D3D8_SHIM_ABI_H */
