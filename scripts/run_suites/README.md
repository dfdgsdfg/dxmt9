# scripts/run_suites

Offline discovery and multi-app regression suites. The application runners
use `run_apps/`. Meson tests exercise the offline search helpers.

- `hunt_temporal.py` — [paired schedule search, TLC controls and replay](../../tests/ephyra/README.md#search-temporal-schedules).
- `hunt_ephyra.py` — [DirectWire V2 cost search](../../tests/ephyra/README.md#search-directwire-costs).

- `run_d3d9_benchmarks.py` — [Hadron first-run setup and twelve-scene sweep](../../experiments/wine/README.md#prepare-or-run-the-twelve-scenes).
  The default prints the plan. `--check` inspects local inputs without Wine,
  and `--run` invokes the catalogue runner once per scene.
- `run_dx9_builtin_oracle_suite.sh` — runs the builtin lane against the
  manifest and compares with oracle outputs.
- `run_dx9_fast_sanity_suite.sh` — fast-sanity suite runner that drives
  the fast-sanity bundle through `run_experiment.py`.
- `run_dx9_oracle_compare_suite.sh` — A/B compares dxmt9 vs reference oracles.
- `run_dx9_performance_suite.sh` — performance probe sweep.
- `run_dx9_regression_suite.sh` — regression sweep over the conformance
  manifest.
- `run_d3d9_conformance.py` — Wine-oracle PE D3D9 conformance suite runner.
- `run_d3d9_fault_matrix.py` — drive one typed `DXMT9_PE_RECORDER_FAULT` or
  StateBlock fault selector per fresh conformance process (`--dry-run` inspects
  without launching Wine).
