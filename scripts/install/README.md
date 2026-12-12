# scripts/install

Wine and Heroic prefix setup helpers. Stage dxmt9 builds into a target Wine
prefix or build native stubs for problematic upstream DLLs. Not wired to
Meson tests.

- `install_heroic_wine.sh` — builds Meson-owned artifacts when possible, then
  copies dxmt9 d3d9.dll, winemetal bridge, and unix provider into a Heroic Wine
  prefix. This includes the `winemetal_dxmt9.so` unix provider target; perf env
  filters and Metal-side fixes live there, so stale copies can invalidate
  3DMark05 sidecar runs.
- `install_heroic_experiment_prefix.sh` — orchestrates a full experiment
  prefix bootstrap (build apps, install Wine bits, run smoke launchers).
