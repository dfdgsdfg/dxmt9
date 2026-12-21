// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef DXMT9_EPHYRA_COM_SLOTS_LEASE_ABI_H
#define DXMT9_EPHYRA_COM_SLOTS_LEASE_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Dxmt9ComSlotsLeaseCommand {
  uint32_t
      op;  // 0=DualComLifetime, 1=ContainerSubresource+LevelSurfaceCache, 2=SegmentedSlotTable, 3=ManagedDirtyRangeMerger, 4=AppProfiles
  uint32_t a;
  uint32_t b;
  uint32_t c;
  uint64_t seed;
} Dxmt9ComSlotsLeaseCommand;

typedef struct Dxmt9ComSlotsLeaseResult {
  uint64_t steps;
  uint64_t com_transitions;
  uint64_t com_destroys;
  uint64_t subresource_hits;
  uint64_t level_cache_hits;
  uint64_t slot_table_appends;
  uint64_t lease_ranges_merged;
  uint64_t lease_coalesced_verified;
  uint64_t profile_lookups;
  uint64_t profile_hits;
  uint32_t error;
  uint32_t failed_step;
} Dxmt9ComSlotsLeaseResult;

Dxmt9ComSlotsLeaseResult dxmt9_ephyra_com_slots_lease(const Dxmt9ComSlotsLeaseCommand* commands,
                                                      size_t count);

#ifdef __cplusplus
}
#endif

#ifdef DXMT9_EPHYRA_SMOKE_MAIN
int main(void) {
  const Dxmt9ComSlotsLeaseCommand commands[] = {
      {0u, 2u, 0u, 0u, 101ull},   // DualCom: AcquirePrivate
      {0u, 1u, 0u, 0u, 102ull},   // DualCom: ReleasePublic -> parent release edge
      {0u, 1u, 0u, 0u, 103ull},   // DualCom: idempotent ReleasePublic when pub==0, priv>0
      {0u, 3u, 0u, 0u, 104ull},   // DualCom: ReleasePrivate -> destroy
      {1u, 3u, 0u, 0u, 201ull},   // ContainerSubresource + LevelSurfaceCache miss
      {1u, 3u, 0u, 0u, 202ull},   // ContainerSubresource + LevelSurfaceCache hit
      {1u, 20u, 1u, 0u, 203ull},  // Overflow slot + destroyAll/releaseAll
      {2u, 40u, 0u, 0u, 301ull},  // SegmentedImmutableSlotTable multi-block append+lookup
      {3u, 0u, 0u, 0u, 401ull},   // ManagedDirtyRangeMerger overlapping/coalesced byte oracle
      {3u, 1u, 0u, 0u, 402ull},   // ManagedDirtyRangeMerger takeCoalesced bit-exact verify
      {4u, 0u, 0u, 0u, 501ull},   // AppProfile catalog known hit
      {4u, 1u, 0u, 0u, 502ull},   // AppProfile catalog adversarial random strings
  };
  const Dxmt9ComSlotsLeaseResult res =
      dxmt9_ephyra_com_slots_lease(commands, sizeof(commands) / sizeof(commands[0]));
  return (res.error == 0u && res.com_transitions >= 4u && res.com_destroys >= 1u &&
          res.subresource_hits >= 1u && res.level_cache_hits >= 1u &&
          res.slot_table_appends >= 20u && res.lease_ranges_merged >= 1u &&
          res.lease_coalesced_verified >= 1u && res.profile_lookups >= 2u && res.profile_hits >= 1u)
             ? 0
             : 1;
}
#endif

#endif  // DXMT9_EPHYRA_COM_SLOTS_LEASE_ABI_H
