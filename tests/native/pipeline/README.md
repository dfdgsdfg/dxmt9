# tests/native/pipeline

Pipeline key determinism, `MTL4Archive` prewarm, async PSO prefetch, blend op
families, and Metal shader compile profile specs.

## Running

```sh
meson test -C build --suite pipeline
```

## Conventions

- Must remain free of PE (`pe/`) and `metal/` includes.
- CPU specs tag `['pipeline', 'cpu']`; Metal compile tests use `.mm` and tag `['pipeline', 'gpu']`.
