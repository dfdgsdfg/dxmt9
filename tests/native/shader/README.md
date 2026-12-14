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
- GPU-backed AIR/AGX specs end with `_gpu_spec.mm` (`_prop_gpu_spec.mm`) and tag `['shader', 'gpu']`.
- Helper/driver executables for the AGX and batch-gate suites (`agx_case_emitter.cpp`, `agx_archive_compile.mm`, `shader_air_batch_gate.mm`, `shader_air_batch_gate_selftest.cpp`) use descriptive tool names rather than `_spec`.
- Register targets in `tests/native/shader/meson.build` with `suite: ['shader', '<cpu|gpu>']`.
