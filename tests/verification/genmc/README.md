# Opt-In GenMC C11/RC11 Memory-Model Verification (`tests/verification/genmc/`)

Bounded stateless model-checking harnesses for dxmt9's lock-free C++11/ARM64
concurrency primitives under C11/RC11 (`memory_order_relaxed`/`acquire`/`release`/`seq_cst`).

Complements:
- **TLA+ / TLC** (`formal/tla/`): abstract protocol safety & weak-fair progress.
- **Lean 4** (`formal/lean/Dxmt9Rings/`): unbounded 64-bit cursor & wraparound arithmetic.
- **GenMC** (`tests/verification/genmc/`): weak-memory-order soundness of the actual
  atomic operations (`LDAR`/`STLR`/`DMB` lowering on ARM64).

## Harnesses

| Harness | Production source | Verified property | `-DMUTANT_BUG` negative control |
|---|---|---|---|
| `direct_queue_dekker_ingest.c` | `src/dxmt9/metal/dxmt9_direct_encode_queue.cpp` | Dekker barrier prevents data race on non-atomic `ingestFn_`/`ingestCtx_` during callback teardown | Drops `seq_cst` to `acq_rel`/`acquire` |
| `direct_queue_admission_wakeup.c` | `src/dxmt9/metal/dxmt9_direct_encode_queue.cpp` | Zero lost wakeup between `queuedBytesAtomic_.fetch_sub` and `waitAdmission` | Drops `fetch_sub` to `acq_rel` |
| `dense_table_seqlock_lookup.c` | `src/d3d9/provider/device_c_dense_table.hpp` | `findLockFree` never returns `NULL` for live handles or new `T*` for erased/reused stale handles | Reverts `erase`/`findLockFree` to `STLR`+`STR relaxed` |
| `shared_command_ring_spsc.c` | `src/d3d9/wire/` + `device_c_direct_wire_ingress.cpp` | SPSC payload visibility and zero overwrite of unread slot | Drops publish store to `relaxed` |
| `uma_const_ring_waterline.c` | `src/d3d9/wire/d3d9_uma_const_ring.hpp` | `gpuCompletedCursor` release/acquire prevents overwrite of in-flight GPU slice | Drops completion store to `relaxed` |

## Running

```sh
# With GenMC installed (opt-in RC11 exhaustive verification + negative controls):
bash tests/verification/genmc/run_genmc.sh

# Without GenMC installed (compile + native pthread smoke check on all 5 harnesses):
bash tests/verification/genmc/run_genmc.sh --compile-only
```
