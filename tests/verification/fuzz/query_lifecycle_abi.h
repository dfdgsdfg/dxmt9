// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef DXMT9_EPHYRA_QUERY_LIFECYCLE_ABI_H
#define DXMT9_EPHYRA_QUERY_LIFECYCLE_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9QueryCommand {
  uint32_t op;
  uint32_t query;
  uint32_t value;
  uint32_t flags;
} Dxmt9QueryCommand;

typedef struct Dxmt9QueryResult {
  uint64_t steps;
  uint64_t begins;
  uint64_t ends;
  uint64_t scope_samples;
  uint64_t flush_polls;
  uint64_t ready_reads;
  uint64_t failed_reads;
  uint64_t pending_reads;
  uint64_t saturated_checks;
  uint64_t warm_heap_allocs;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9QueryResult;

Dxmt9QueryResult dxmt9_ephyra_query_lifecycle(const Dxmt9QueryCommand* commands, size_t count);

/* One row of 13 uint32_t values per ordered action, up to 64 actions.
 * Action, Control and QueryEvent are defined in tests/native/pe/query_schedule_helper.hpp. */
int dxmt9_ephyra_query_schedule(const uint32_t* actions, size_t count, uint32_t grouped,
                                uint32_t control, uint32_t* events, size_t words);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9QueryCommand commands[] = {
      {0u, 0u, 0u, 0u},    // IssueBegin q0
      {2u, 0u, 150u, 0u},  // PassDrawContribution +150
      {1u, 0u, 0u, 0u},    // IssueEnd q0
      {3u, 0u, 0u, 0u},    // AdvanceInitializerFence
      {4u, 0u, 150u, 0u},  // CompletePassContribution (before flush -> still S_FALSE!)
      {6u, 0u, 0u, 0u},    // GetData(doNotFlush)
      {6u, 0u, 0u, 1u},    // GetData(flush) -> reaches S_OK == 150!
  };
  const Dxmt9QueryResult res =
      dxmt9_ephyra_query_lifecycle(commands, sizeof(commands) / sizeof(commands[0]));
  return (res.error == 0u && res.ready_reads == 1u && res.warm_heap_allocs == 0u) ? 0 : 1;
}
#endif

#endif  // DXMT9_EPHYRA_QUERY_LIFECYCLE_ABI_H
