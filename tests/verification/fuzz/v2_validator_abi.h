/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef DXMT9_EPHYRA_SMOKE_MAIN
#pragma once
#endif
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9EphyraResult {
  uint32_t valid;
  uint32_t error_class;   /* Production CommandChunkValidationStatus ordinal. */
  uint32_t pre_effect_ok; /* Rejection published no imported spans. */
  uint32_t ub_check;      /* 0 = not measured; sanitizers are a separate build gate. */
  uint64_t steps;         /* Structural input work units, NOT measured validator steps. */
} Dxmt9EphyraResult;

/* Caller provides readable bytes for size; null is allowed only for size zero.
 * No registry, retain, lease or backend exists in this target. */
Dxmt9EphyraResult dxmt9_ephyra_v2_validator(const uint8_t* bytes, size_t size, uint32_t version,
                                            uint32_t record_count, uint32_t handle_count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
#include <stdio.h>
int main(void) {
  const uint32_t empty[] = {2, 48, 32, 16, 48, 0, 48, 0, 48, 0, 0, 0};
  Dxmt9EphyraResult good = dxmt9_ephyra_v2_validator((const uint8_t*)empty, sizeof(empty), 2, 0, 0);
  Dxmt9EphyraResult bad =
      dxmt9_ephyra_v2_validator((const uint8_t*)empty, sizeof(empty) - 1, 2, 0, 0);
  if (!good.valid || bad.valid || !good.pre_effect_ok || !bad.pre_effect_ok) return 1;
  printf("V2 C ABI smoke passed: valid=%u rejected=%u pre_effect=%u steps=%llu\n", good.valid,
         !bad.valid, bad.pre_effect_ok, (unsigned long long)good.steps);
  return 0;
}
#endif
