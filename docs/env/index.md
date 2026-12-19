# dxmt9 Environment Variables

Index of `DXMT*` environment variables honored by the dxmt9 runtime or
repository harnesses. The full per-knob tables live in the per-domain
`<domain>.md` files; this file is the map so a
developer can find every knob without grepping. Regenerate the raw var list
from source on demand:

```sh
rg -o '"DXMT9_[A-Z0-9_]+"' src scripts/run_apps scripts/run_suites scripts/perf scripts/tracing scripts/tools scripts/check | sort -u
```

A flag is "set" when its value is a non-empty string that is not `0`, unless
documented otherwise.

## Domains

| Domain file | Covers |
|---|---|
| [`capture.md`](capture.md) | **Capture / Debug** — frame capture, texture/shader dumps, and validation. |
| [`logging.md`](logging.md) | **Logging / Tracing / Config** — log level, log path, trace switches, and `dxmt9.conf` / `DXMT9_CONFIG*` runtime overrides. |
| [`perf.md`](perf.md) | **Perf counters** — counter system, per-frame snapshot, and 3DMark05 GT1 perf-probe launcher knobs. |
| [`present.md`](present.md) | **Present policy** — present-acquire / boundary / latency tuning. |
| [`renderer.md`](renderer.md) | **Renderer / Frame Graph** — backend selection, modern-renderer feature gates, and DAG debug export. |
| [`cache.md`](cache.md) | **Pipeline cache** — archive prewarm and cache-root controls. |
| [`encoder.md`](encoder.md) | **Encoder / state debug** — force-state knobs, index-cache locality opt-ins, and 3DMark05/Xcode backend-shape classifiers. |
| [`bridge.md`](bridge.md) | **PE bridge / recorder** — PE-side chunk recorder diagnostics. |
| [`adapter.md`](adapter.md) | **Adapter spoofing / Compatibility** — D3D9 driver ID overrides and known-issue opt-out / opt-in flags. |
| [`wine.md`](wine.md) | **Cross-process / Wine / Apple-side** — Wine, PE/unix bridge, experiment-harness plumbing, and macOS / Metal toolchain knobs. |

## Notes

- Values are read once at process start (typically inside a static
  initializer) — changing them after dxmt9 has loaded does not take
  effect.
- A zero string (`""`) and `"0"` mean "off" for boolean flags.
- For tunable numerics, an unparseable value falls back to the default.
- These files are **descriptive**, not a behavioral spec — for that, see
  `specs/`. An environment variable's existence alone does not make it a
  supported renderer mode.
