# tools

Standalone developer utilities and diagnostic probes (not runtime binaries,
tests, or per-game compatibility shims). All three tools are compiled by Meson
in `tools/meson.build` so they remain warning-clean across Darwin and Windows
cross builds.

| File | Build | Purpose |
|---|---|---|
| `dxmt9_thread_cpu.cpp` | Meson (`dxmt9-thread-cpu` on Darwin) | Queries Darwin thread user/system CPU time via Mach/libproc APIs for observer calibration and peer tests. |
| `dump_winemetal_shader.cpp` | Meson (`dxmt9-dump-winemetal-shader` on Darwin) | Inspects `winemetal` shader containers and translates D3DBC bytecode to Metal/AIR via C++ runtime helpers. |
| `caps_dump.c` | Meson (`dxmt9-caps-dump` on Windows cross builds) | Queries and prints `IDirect3D9::GetDeviceCaps` capabilities under Wine/Windows. |
| `winctl/tool_winctl.cpp` | `scripts/build_apps/build_tool-winctl.sh` | Win32 GUI automation helper used by wild benchmark launchers (`app-d3d9-3dmark06`, `app-d3d9-sfiv-benchmark`, `app-d3d9-tlr-benchmark`). |
