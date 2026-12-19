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
