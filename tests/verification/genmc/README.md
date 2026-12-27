# Opt-In GenMC C11 / RC11 Weak-Memory Verification Suite

Bounded stateless model-checking harnesses for dxmt9 lock-free concurrency
primitives under C11/RC11 (ARM64 weak memory model):

| Harness | Production Target | Mutant Negative Control (`-DMUTANT_BUG`) |
|---|---|---|
| `direct_queue_dekker_ingest.c` | `DirectEncodeQueue` callback teardown | `acq_rel`/`acquire` Dekker race |
| `direct_queue_admission_wakeup.c` | `DirectEncodeQueue` admission rollback/dequeue | `acq_rel` rollback lost-wakeup |
| `dense_table_seqlock_lookup.c` | `DenseDeviceSlotTable` SeqLock lookup | `STLR+STR` release+relaxed erase race |
| `shared_command_ring_spsc.c` | `D9CSharedCommandRingHeader` SPSC ring | `relaxed` publish/consume data race |
| `uma_const_ring_waterline.c` | `UmaConstRing` completion waterline | premature slot overwrite before release |
| `replay_waterline_retire.c` | `ReplayWaterlineTracker` out-of-order retire | weakened `seq_cst` lost contiguous advance |
| `shared_upload_ring_tracker.c` | `SharedUploadRingConsumerTracker` | reversed GPU `noted`/`pending` load order |
| `segmented_slot_table_publish.c` | `SegmentedImmutableSlotTable` append/lookup | relaxed block/slot/size publication race |
| `flight_recorder_seqlock.c` | `dxmt9::flight::record` / `dump` seqlock | pre-fix missing release/acquire fences |
| `tracing_batch_transport.c` | `dxmt9::tracing::BatchTransport` block recycle | relaxed recycle store data race |

## Running

- **Automatic in `meson test -C build`**: registered as `dxmt9-genmc-smoke`
  (runs full GenMC safe + mutant exploration when `genmc` is installed, or
  `-std=c11 -Wall -Wextra -Werror -pthread` compile + native smoke otherwise).
- **Strict full GenMC exploration** (fails if `genmc` is not in `PATH`):
  ```sh
  bash tests/verification/genmc/run_genmc.sh --strict
  ```
- **Compile + native smoke only**:
  ```sh
  bash tests/verification/genmc/run_genmc.sh --compile-only
  ```
