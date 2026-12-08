# Private applegpu disassembler pin

Source: https://github.com/dougallj/applegpu.git, resolved commit
`28dd80468d4a6c94fa4dac34ed488196f5fedc5f`.

The checked-in dev/test verification files are unmodified upstream artifacts.
SHA-256:

| File | SHA-256 |
|---|---|
| `LICENSE` | `53fb6880ee8dd5ff3470ac16823d1d017e811a7e9fd731227169a2cf95da440e` |
| `applegpu.py` | `986f6c6ec5547c5f61e357c7c0df614cb05b3382eed705d4ef7a79c4d3a2c46f` |
| `disassemble.py` | `e7ef4908a0e35fb62c4c81b8f063f5235cec0221cd377fd3fdfe23981a0b86bd` |
| `fma.py` | `bc342220f04fc20227d7915af3163bf116daa9e16c49d45da8d876c20f96d539` |
| `srgb.py` | `21aafd33b0134634ec5a7bd2ec38370b876658855e83d348fe0f3b4957068205` |
| `compiler_explorer_tools/metal-archive-extractor.cpp` | `8087080453ce1eccc34b7e43fe7569bc1248e01fb0ee2d1e1df3a0c459618867` |
| `compiler_explorer_tools/metal-compile-tool.m` | `6097dbec404629da7ec54ce81856656a5abca4afe49a71b6703ba40dfc670d1b` |

`dougallj/applegpu` is BSD-3-Clause licensed (with `fma.py` derived from Go's
BSD-3-Clause `math/fma.go`). The unmodified upstream license is retained in
`LICENSE`. This subproject is for native macOS dev/test verification only; do
not configure it on cross/Windows builds or link any target against PE
(`d3d9.dll`, `winemetal_dxmt9.dll`) or unix runtime (`winemetal_dxmt9.so`)
binaries.
