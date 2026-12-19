# tests/native/metal

Metal 4 backend, DirectWire command encoder, pass lowering / TBDR barrier
tracker, query fence / end-marker policies, and live Metal 4 GPU readback oracles.

## Running

```sh
# CPU-only DirectWire / encoder / DAG specs
meson test -C build --suite metal --no-suite gpu

# Full Metal suite including live MTL_DEBUG_LAYER=1 GPU oracles
meson test -C build --suite metal
```

## Conventions

- GPU-bound specs use `.mm` (or explicit Metal helper) and `suite: ['metal', 'gpu']`.
- CPU specs use `.cpp`, never import Apple/Metal frameworks, and tag `suite: ['metal', 'cpu']`.
- Reference oracles shared with `tests/verification/fuzz/` live in `benchmarks/direct_wire_reference.hpp` (exposed via `dxmt9_benchmarks_inc`).
