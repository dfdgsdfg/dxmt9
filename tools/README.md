# tools

Standalone developer utilities and diagnostic probes (not runtime binaries,
tests, or per-game compatibility shims).

| File | Build | Purpose |
|---|---|---|
| `dxmt9_thread_cpu.cpp` | Meson (`dxmt9-thread-cpu` on Darwin) | Queries Darwin thread user/system CPU time via Mach/libproc APIs for observer calibration and peer tests. |
| `caps_dump.c` | Standalone Win32 probe | Queries and prints `IDirect3D9::GetDeviceCaps` capabilities under Wine/Windows. |
| `dump_winemetal_shader.cpp` | Standalone host/unix probe | Inspects `winemetal` shader containers and translates D3DBC bytecode to Metal/AIR via C++ runtime helpers. |
