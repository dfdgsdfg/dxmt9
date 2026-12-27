# dxmt9 Environment Variables — Logging / Tracing

Part of the [`index.md`](index.md)
index (log level, log path, trace switches). A flag is "set" when its value is
a non-empty string that is not `0`, unless documented otherwise. See the index
for global notes.

## Logging / Tracing

| Var | Purpose | Default |
|---|---|---|
| `DXMT9_LOG_LEVEL` | `Error` / `Warn` / `Info` / `Debug` / `Trace` | `Warn` |
| `DXMT9_LOG_PATH` | Redirect log to file | stderr |
| `DXMT9_CONFIG_FILE` | Explicit path to `dxmt9.conf` (overrides `<exe-dir>/dxmt9.conf`) | `<exe-dir>/dxmt9.conf` |
| `DXMT9_CONFIG` | Inline semicolon-separated `key=value` runtime configuration overrides parsed at Tier 2 precedence (see `docs/configuration.md`) | unset |
| `DXMT9_BORDERLESS` | Strip top-level D3D9 window titlebar/borders (`1`/`0`; aliases `dxmt9.borderless`) | unset (`True`) |
| `DXMT9_RETINA_MODE` / `DXMT9_WINE_RETINA_MODE` | Override Wine Mac Driver `RetinaMode` in runner/config (`1`/`0`; aliases `dxmt9.retinaMode`) | unset (`False`) |
| `DXMT9_TRACE_FILE` | Trace output file | unset |
| `DXMT9_TRACE_RENDER` | Trace render encoder | unset |
| `DXMT9_TRACE_QUEUE` / `DXMT9_TRACE_QUEUE_FROM` | Trace queue events | unset |
| `DXMT9_FLIGHT` | Lock-free always-on flight recorder (`1`/`on`, `exit` to also dump on normal exit, `0`/`off` to disable) | `1` |
| `DXMT9_FLIGHT_PATH` | Directory for automatic `<exe>.flight` dumps on GPU error, wait timeout, fail-stop, or `SIGABRT` | `~/Library/Logs/dxmt9` |
| `DXMT9_FLIGHT_TIMEOUT_MS` | GPU wait timeout threshold (ms) before emitting a `gpu_timeout` `.flight` dump (`0` disables timeout dump) | `10000` |
| `DXMT9_FLIGHT_NO_SIGNAL` | Skip installing the `SIGABRT` crash-dump handler (`1`/`0`; `SIGSEGV`/`SIGBUS`/`SIGILL`/`SIGTRAP` are never hooked) | `0` |

## Native Perfetto Capture

| Variable | Meaning |
|---|---|
| `DXMT9_TRACE_CONFIG` | Absolute path to the immutable `dxmt9.trace.request.v1` request written by the catalogue runner. Requires an explicit `-Ddxmt9_perfetto=true` unix build; absent means no session or SDK initialization. |
| `DXMT9_TRACE_RECEIPT` | Runner-selected receipt destination, bound to the frozen request. A missing or incomplete receipt fails the requested tracing gate independently of workload status. |
| `DXMT9_TRACE_PE` | Exact value `1` enables bounded PE chunk-boundary batches with QPC and creation identities. The runner sets this only for explicitly requested PE coverage. Disabled paths do not read clocks or cross the bridge. |

Use `run_experiment.py run <app-id> --trace --trace-dry-run`
to inspect the resolved window and paths. GPU/PE clocks retain their source
identity until calibration qualifies alignment. See
[`specs/tracing/spec.md`](../../specs/tracing/spec.md).

The default overview emits bounded queue-depth counters without enabling
`DXMT9_TRACE_QUEUE` text output. Explicit queue/progress logs remain available
for hang diagnostics. Traced experiment attempts index legacy CPU/wait files
and structured workload-log fields in `observations.sqlite`; see the
[capture and SQL workflow](../../agents/skills/cputrace/references/perfetto.md).
