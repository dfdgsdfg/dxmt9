# tests/native/observability

Perfetto session/lifecycle/artifact/GPU-retirement tracing, observation sinks
(`detail_rows`, `value_batch`, snapshot/diagnostic sinks), query observers, and
perf counter diagnostic specs (`src/dxmt9/{tracing,observations,perf}/`).

## Running

```sh
meson test -C build --suite observability
```

## Conventions

- CPU `.cpp` specs keep free of `pe/` and `metal/` includes and tag `['observability', 'cpu']`.
- End-to-end GPU capture harness uses `.mm` (`tracing_production_capture_gpu_spec.mm`) and tags `['observability', 'gpu']`.
