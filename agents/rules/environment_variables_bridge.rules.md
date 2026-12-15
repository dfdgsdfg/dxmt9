# dxmt9 Environment Variables — PE bridge / recorder

Part of the [`environment_variables.rules.md`](environment_variables.rules.md)
index (PE-side chunk recorder diagnostics). A flag is "set" when its value is a
non-empty string that is not `0`, unless documented otherwise. See the index
for global notes.

## PE bridge / recorder

Capture-only Unix ingress over the persistent shared command ring is the sole
production transport. Validation, retained wrappers and backing capture stay at
ingress; publication/marking owns stamps. Mutation drains, final GPU-use stamps
and completion watermarks remain mandatory.

| Var | Purpose | Default |
|---|---|---|
| `DXMT9_PE_RECORDER_FAULT` | Bounded, one-shot common PE recorder seam for typed matrix evidence; unset/empty is the production path. Set one point (`capacity_pre_reserve`, `retain_acquire`, `bridge_pre`, `bridge_entered`, `capture_disposition`, `capture_throw`, `reset`, or `teardown`). `retain_acquire` is injected at the typed unique-retain boundary: bare or hexadecimal `retain_acquire=0xHRESULT` fails before the first unique retain, while decimal `retain_acquire=0`, `=1`, or `=N` fails after 0, 1, or N successful unique retains (duplicates do not consume the budget). Other points optionally take an exact unsigned HRESULT. Each point is consumed once per fresh process. | unset |
| `DXMT9_WOW64_LOW4GB_TEXTURE_BACKING` | Opt-in lazy promotion of lockable repeat/dynamic 32-bit WoW64 texture/surface CPU byte backings (`LevelByteStorage`) into sub-4GB memory (`allocateLow4GB`) on `LockRect` (excluding compressed multi-slice volumes). Default OFF (`0`) because CoP's transient `Low4GBBlockPool` achieves a 99.98% hit rate whereas permanent per-texture low-4GB allocations incurred `+590 ms` `NtAllocateVirtualMemory` scan/fault overhead; set `1` to opt in. | `0` |
| `DXMT9_WOW64_LOW4GB_TEXTURE_BACKING_MAX_MB` | Maximum aggregate sub-4GB bytes (`Low4GBBackingBudget`, MiB, clamped `[0, 512]`) reserved by lazy WoW64 texture/surface backing promotions before falling back to heap + shadow. | `96` |
| `DXMT9_PE_FORCE_RECORDER_LOCK` | Force `recorderMutex_` on even when the app did not pass `D3DCREATE_MULTITHREADED` in `CreateDevice`'s `BehaviorFlags`. Native D3D9 takes its device lock only under that flag; without it `D3D9DeviceImpl` skips the recursive-mutex lock/unlock on every PE recorder append (`recorderLockRequired_`, resolved once at construction via `dxmt9PeRecorderLockRequired()` in `src/d3d9/pe/d3d9_pe_device.cpp`). | follows `D3DCREATE_MULTITHREADED` |
| `DXMT9_PE_EVENT_STALL_LATCH` | EVENT submission override. `2` latches 16 distinct pending FLUSH issues in the last 32 ENDs, pauses after 64 clean issues and resumes after another stall. `1` keeps the latch awake until the epoch changes. `0` reevaluates the rolling threshold on each END. | `2` |
| `DXMT9_PE_OCCLUSION_STALL_HINT` | OCCLUSION submission override. If either of the preceding two issues stalled, `2` groups adjacent queries until a draw follows an occlusion END and `1` submits immediately at END. Both share one optional attempt per device between published Presents. `0` disables early occlusion submission. | `2` |
| `DXMT9_TEST_QUERY_SUBMISSION` | Conformance fixtures only. Use `1` for non-FLUSH completion, FLUSH fallback, visibility and pixels. `2` adds a multithreaded device, concurrent EVENT reads and an adjacent OCCLUSION BEGIN on another thread. `3` exercises grouped OCCLUSION with indexed and unindexed software vertex processing. Set `DXMT9_PE_CHUNK_MAX_RECORDS=16` to make Present fill its writer. | unset |
| `DXMT9_PE_RECORDER_CHUNK_LOG` | Emit PE recorder chunk boundary logs | `0` |
| `DXMT9_TEST_INLINE_CONSTANT_CASE` | Conformance-fixture selector only (`d3d9_inline_constants.cpp`), not a renderer knob. Unset runs the original six-family A-A-B-A pixel sequence; `stateblock` checks recorded-state isolation, Apply and Capture via independent A-B-A-A pixels and exact getters. Unknown values fail before COM creation. | unset |
| `DXMT9_PE_MODULE_MAP` | Diagnostic: at device creation, dump every loaded module's `base`/`size` plus one in-module probe address as `[dxmt9-pe-module-map]` Info lines. Zero cost unset; run with `DXMT9_LOG_LEVEL=info`. | `0` |
| `DXMT9_PE_STATEBLOCK_FAULT` | Bounded, one-shot StateBlock fault seam for PE transaction evidence (`capture_pre`, `apply_pre`, `end_pre`, `alloc_pre`, `bridge_pre`, `capture_entered`, `apply_entered`, `end_entered`, or `bridge_entered`), optionally with an exact unsigned HRESULT. Diagnostic/test-only. | unset |
| `DXMT9_PE_CHUNK_MAX_RECORDS` | Override max pending PE chunk records before commit (clamped to `4096`). | `2048` |
| `DXMT9_PE_CHUNK_MAX_BYTES` | Override max pending PE chunk bytes before commit (clamped to `16 MiB`). | `917504` (`896 KiB`) |

The two [query submission overrides](../../specs/d3d9/queries/spec.md#31-pe-submission-hints-r-core-115g)
are independent. Each accepts exactly `0`, `1` or `2`. Missing, empty and
unrecognized values select that policy's default at first device creation.
