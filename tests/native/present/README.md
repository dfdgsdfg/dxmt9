# tests/native/present

Swapchain present acquisition policy, frame-latency boundary, vsync policy, and
command-buffer split property specs.

## Running

```sh
meson test -C build --suite present
```

## Conventions

- Pure C++ CPU specs only; keep free of `pe/` and `metal/` includes.
- Register targets in `tests/native/present/meson.build` with `suite: ['present', 'cpu']`.
