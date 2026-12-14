# tests/native/resources

Resource pool, `HandleArena`, `MTLHeap` small-resource pooling, resource hazard /
lifetime FSMs, buffer/surface upload rings, and mipmap generation specs.

## Running

```sh
meson test -C build --suite resources
```

## Conventions

- Must remain free of PE (`pe/` / `d3d9_pe_*`) includes.
- CPU specs use `.cpp` (`suite: ['resources', 'cpu']`); Metal GPU specs use `.mm` (`suite: ['resources', 'gpu']`).
