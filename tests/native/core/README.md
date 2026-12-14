# tests/native/core

Core D3D9 frontend device, lifecycle, format caps, COM wrapper, FFP state key,
coverage, and RESZ specs (`src/d3d9/core/`).

## Running

```sh
meson test -C build --suite core
```

Shared helpers live in `core_spec_fixtures.hpp`.

## Conventions

- Pure C++ CPU specs only (no `.mm` or Apple/Metal framework imports).
- Register targets in `tests/native/core/meson.build` with `suite: ['core', 'cpu']`.
