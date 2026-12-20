// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef DXMT9_EPHYRA_DIRECT_BINDING_SHADOW_ABI_H
#define DXMT9_EPHYRA_DIRECT_BINDING_SHADOW_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9ShadowCommand {
  uint32_t op;
  uint32_t slot;
  uint64_t handle;
  uint64_t offset;
  uint32_t a;
  uint32_t b;
  uint32_t c;
  uint32_t d;
} Dxmt9ShadowCommand;

typedef struct Dxmt9ShadowResult {
  uint64_t steps;
  uint64_t passes;
  uint64_t draws;
  uint64_t set_buffer_ops;
  uint64_t set_offset_ops;
  uint64_t skip_ops;
  uint64_t warm_heap_allocs;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9ShadowResult;

Dxmt9ShadowResult dxmt9_ephyra_direct_binding_shadow(const Dxmt9ShadowCommand* commands,
                                                     size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9ShadowCommand commands[] = {
      {0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u},  {2u, 0u, 1u, 0u, 0u, 0u, 0u, 0u},
      {4u, 0u, 10u, 0u, 0u, 0u, 0u, 0u}, {4u, 0u, 10u, 64u, 0u, 0u, 0u, 0u},
      {13u, 0u, 0u, 0u, 0u, 0u, 0u, 0u}, {5u, 0u, 0x8001u, 128u, 0u, 0u, 0u, 0u},
      {13u, 0u, 0u, 0u, 0u, 0u, 0u, 0u}, {4u, 0u, 10u, 64u, 0u, 0u, 0u, 0u},
      {13u, 0u, 0u, 0u, 0u, 0u, 0u, 0u}, {1u, 0u, 0u, 0u, 0u, 0u, 0u, 0u},
  };
  const Dxmt9ShadowResult result =
      dxmt9_ephyra_direct_binding_shadow(commands, sizeof(commands) / sizeof(commands[0]));
  return (result.error == 0u && result.draws == 4u && result.set_offset_ops == 1u &&
          result.warm_heap_allocs == 0u)
             ? 0
             : 1;
}
#endif

#endif  // DXMT9_EPHYRA_DIRECT_BINDING_SHADOW_ABI_H
