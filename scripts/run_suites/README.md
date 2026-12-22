# scripts/run_suites

Offline discovery and multi-app regression suites. The application runners
use `run_apps/`. Meson tests exercise the offline search helpers.

- Formal-bound hunt drivers (`hunt_temporal.py`, `hunt_ephyra.py`,
  `query_monitor.py`, `queued_pass_cost.py`) and workload seed builders/profiles
  now live under `tests/verification/{hunt,seeds}/` (see
  [tests/verification/README.md](../../tests/verification/README.md) and
  [fuzz/README.md](../../tests/verification/fuzz/README.md)).

- `run_d3d9_benchmarks.py` — [Hadron first-run setup and twelve-scene sweep](../../experiments/wine/README.md#prepare-or-run-the-twelve-scenes).
  Repeat `--scene` to select specific scenes, for example `--scene 06-gt2 --scene sfiv`.
  The default prints the plan. `--check` inspects local inputs without Wine,
  and `--run` invokes the catalogue runner once per scene. FEX DynamicL1Cache
  defaults to fixed (`--fex-l1 adaptive|default` select alternatives).
  For a sampled SFIV run, join encoder work and producer calls offline with
  [analyze_present_work.py](../perf/analyze_present_work.py). Supply the same
  run's `--host dxmt9.log`, `--producer <exe>_dxmt9.log`, inclusive
  `--first` and `--last` Present ordinals and an `--out` JSON file.
  The default window is 13,861 through 17,880. The report keeps overlapping
  worker and producer times separate. See the
  [sampling contract](../../docs/env/perf.md#per-present-work-samples).
- `run_d3d9_conformance.py` — Wine-oracle PE D3D9 conformance suite runner.
- `run_d3d9_fault_matrix.py` — drive one typed `DXMT9_PE_RECORDER_FAULT` or
  StateBlock fault selector per fresh conformance process (`--dry-run` inspects
  without launching Wine).
- `run_tsan_ubsan.sh` — configure, build, and execute the host-only
  `build-tsan-ubsan/` (`TSan + UBSan`) verification lane with Lake-built oracles.
  Defaults to native CPU suites plus targeted GPU specs. Pass `--cpu-only` for
  headless CI, `--quick` for the fast local concurrency slice, or `--gpu` for
  the targeted Metal GPU subset.
