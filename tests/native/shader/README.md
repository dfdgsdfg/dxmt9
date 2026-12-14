# tests/native/shader

D3DBC bytecode decoder, SSA IR optimization, FFP/MSL/AIR translation, uniform
layout, VS constant bank split, and AGX archive/ABI verification gates.

## Running

```sh
# Fast pure-C++ CPU shader specs
meson test -C build --suite shader --no-suite gpu

# Full shader suite including Metal AIR / AGX GPU gates
meson test -C build --suite shader
```

## Conventions

- Pure C++ sources (`.cpp`) stay free of `d3d9/`, `winemetal/`, and Apple/Metal includes.
- GPU-backed AIR/AGX tests use `.mm` (or `agx_archive_compile.mm`) and tag `'gpu'`.
- Register targets in `tests/native/shader/meson.build` with `suite: ['shader', '<cpu|gpu>']`.
