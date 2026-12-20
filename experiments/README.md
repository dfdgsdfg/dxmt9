# Experiments

Experiments are end-to-end runs against real D3D9 applications under the
current `dxmt9` runtime.

## Directory layout

| Subdir | Committed? | Purpose |
|---|---|---|
| `apps_3rd/` | no | External installs (3DMark, SFIV, STALKER, Unigine, etc.). |
| `prefixs/` | no | Per-experiment Wine prefixes. |
| `wine/` | mixed | `manifest.toml` + README committed; bundles ignored. |
| `launchers/` | yes | Per-app launcher scripts. |
| `analysis/` | yes | Reusable offline analysis definitions and SQL queries; see [analysis layout](analysis/README.md). |
| `output/` | partial (`.gitkeep` only) | Run results. |
| `output/analysis/<analysis-id>/` | no | Derived analysis manifests, DuckDB databases, Parquet tables and query results. |
| `shader-dumps/` | partial (`README.md` only) | Local D3DBC bytecode dumps (`DXMT9_DUMP_SHADER_BYTECODE_DIR`) + per-bundle `MANIFEST.toml` provenance; bundles ignored. |
| `references/` | partial (`.gitkeep` only) | Reference screenshots (optional per catalogue entry). |
| `CATALOGUE.toml` | yes | Manifest of every experiment. |

Spec: `specs/experiments/runtime/{requirements,spec}.md`.

Primary entrypoint:

```sh
scripts/run_python.sh scripts/run_apps/run_experiment.py list
scripts/run_python.sh scripts/run_apps/run_experiment.py run conf-d3d9-triangle
scripts/run_python.sh scripts/run_apps/run_experiment.py run conf-d3d9-triangle --build
scripts/run_python.sh scripts/run_apps/run_experiment.py run app-d3d9-3dmark06 --wine-id hadron-0.4.1
scripts/run_python.sh scripts/run_apps/run_experiment.py run app-d3d9-sfiv-benchmark --wine-id hadron-0.4.1 --binary "/path/to/StreetFighterIV_Benchmark.exe"
```

Multi-scene wild benchmark sweep and Wine-oracle PE conformance suite:

```sh
scripts/run_python.sh scripts/run_suites/run_d3d9_benchmarks.py --check
scripts/run_python.sh scripts/run_suites/run_d3d9_conformance.py --help
```

### STALKER-specific worker tuning

The STALKER CoP launcher defaults to unrestricted engine threads and unmodified
preset `snd_targets` (32 voices on High), paired with OpenAL Soft (`wasapi`,
`[eax] enable = false`, `stereo-encoding = basic`, `resampler = linear`):

```sh
DXMT9_STKCOP_LANE=day DXMT9_STKCOP_PRESET=high DXMT9_STKCOP_VID_MODE=1280x720 \
  scripts/run_python.sh scripts/run_apps/run_experiment.py run app-d3d9-stkcop-bench
```

Optional overrides (`DXMT9_STKCOP_EXTRA_ARGS` and `DXMT9_STKCOP_SND_TARGETS`)
tune X-Ray engine helpers and audio channels, not dxmt9 replay/encode threads.

### STALKER audio-controlled renderer lane

To cap threads or voices explicitly (for example when testing legacy Creative
`wrap_oal`), set `DXMT9_STKCOP_EXTRA_ARGS` and/or `DXMT9_STKCOP_SND_TARGETS`
(4–32):

```sh
DXMT9_STKCOP_EXTRA_ARGS='-max-threads 2' DXMT9_STKCOP_SND_TARGETS=16 \
  scripts/run_python.sh scripts/run_apps/run_experiment.py run app-d3d9-stkcop-bench
```

Always label the active thread/audio controls when reporting comparisons across
backends or presets, and keep worker count, renderer, resolution, and preset
fixed when comparing original versus capped audio.

`stkcop-requested.ltx`, `stkcop-after-run.ltx` and `stkcop-controls.txt` preserve
requested configuration and the engine's post-run file. They do not by
themselves prove source allocation or audible correctness. Qualify source
count separately, then compare observer-OFF runs in ABBA order.

All launcher runs lock the shared app tree and restore the previous
`test.ltx`/`user.ltx` bytes (or prior absence) on normal/error exit. Concurrent
launches fail before staging. An uncatchable kill may leave
`.dxmt9-experiment-config-lock` with recovery copies: stop the game, restore
those files and remove the stale lock manually. Never clear a live run's lock.

Stale temp-prefix cleanup for interrupted suite runs:

```sh
scripts/run_python.sh scripts/tools/cleanup_dxmt9_temp_prefixes.py --dry-run
scripts/run_python.sh scripts/tools/cleanup_dxmt9_temp_prefixes.py --all
```

Notes:

- `run_experiment.py` now cleans auto-created temp prefixes on normal exit and on
  `SIGINT`/`SIGTERM`/`SIGHUP`
- auto-created temp prefixes now live under `tmp/prefixes` in the repo root by
  default
- oracle/regression suite wrappers run stale temp-prefix cleanup automatically
  before starting
- use the cleanup script when earlier runs were killed hard or the machine was
  interrupted and old `dxmt9-exp-*` prefixes remain under that temp root

Build-then-run via the consolidated runner. Pass `--build` to invoke the
app's `build_script` (declared in `CATALOGUE.toml`) before launching:

```sh
scripts/run_python.sh scripts/run_apps/run_experiment.py run conf-d3d9-triangle --build
```

Wrappers that still need extra setup (default-prefix injection or installer
extraction) remain as shell scripts:

```sh
scripts/run_python.sh scripts/run_apps/run_experiment.py run app-d3d9-sfiv-benchmark --binary "~/Downloads/StreetFighterIV_Benchmark.exe"
```

3DMark06 is commercial and is not vendored. Place a complete installed payload
with `3DMark06.exe` at
`experiments/apps_3rd/app-d3d9-3dmark06/`, or pass its absolute POSIX path with
`--binary`. The first runtime qualification must verify that the installed
edition accepts the per-test command-line switches; those switches are normally
a Professional Edition feature. Examples:

```sh
DXMT9_3DMARK06_LANE=gt1 \
DXMT9_3DMARK06_RESULT_FILE=dxmt9_gt1.3dr \
  scripts/run_python.sh scripts/run_apps/run_experiment.py run app-d3d9-3dmark06

DXMT9_3DMARK06_LANE=hdr1 \
DXMT9_3DMARK06_RESULT_FILE=dxmt9_hdr1.3dr \
  scripts/run_python.sh scripts/run_apps/run_experiment.py run app-d3d9-3dmark06

DXMT9_3DMARK06_LANE=cpu \
  scripts/run_python.sh scripts/run_apps/run_experiment.py run app-d3d9-3dmark06
```

3DMark05 uses the same convention through `DXMT9_3DMARK05_LANE`. Named results
are preserved in `result.json:benchmark_lane`; reserve the product-specific
`*_ARGS` variables for custom selections that have no canonical preset.
Catalogue runs automatically supply a unique product-specific `.3dr` result
basename when `DXMT9_3DMARK*_RESULT_FILE` is unset. Newly created or overwritten
regular result files are copied atomically to `<output>/benchmark-results/` and
listed with their source and digest in `result.json:benchmark_result_files`.
Editions that do not emit a file record `status=not_emitted`; stale files in the
benchmark directory are not reused.

The runner:

- reads [`CATALOGUE.toml`](./CATALOGUE.toml)
- stages `d3d9.dll`, `winemetal_dxmt9.dll`, and `winemetal_dxmt9.so` into a Wine runtime/prefix
- runs the selected launcher
- captures the presented back buffer directly from dxmt9 when `capture_frame` is set
- falls back to window capture only when an internal frame dump is unavailable
- writes `actual.png`, `diff.png`, `ssim.txt`, `dxmt9.log`, and `result.json`

Active smoke fixture:

- `conf-d3d9-triangle` — lightweight self-validating Wine/WoW64/tracing smoke
  fixture (`tests/integration/d3d9_triangle/`, built via
  `scripts/build_apps/build_conf-d3d9-triangle.sh`). The Win32 GUI automation
  helper `tool-winctl` lives under `tools/winctl/`
  (`scripts/build_apps/build_tool-winctl.sh`).

Wild commercial/freeware benchmark and game targets (`app-d3d9-*`):

- See [`CATALOGUE.toml`](./CATALOGUE.toml) for the full 18-entry list
  (`3dmark03`, `3dmark05`, `3dmark06`, `3dmark2001se`, `aquamark3`,
  `dark-messiah-demo`, `dmc4-benchmark`, `ffxi-bench3`, `ffxiv-arr-bench`,
  `heaven-benchmark`, `oblivion`, `re5-benchmark`, `sanctuary-benchmark`,
  `sfiv-benchmark`, `stkcop-bench`, `tlr-benchmark`, `tropics-benchmark`,
  `valley-benchmark`).
- `app-d3d9-sfiv-benchmark`:
  - keep the Wine prefix fresh; if the benchmark starts failing after local DLL
    or `winetricks` experiments, recreate the prefix instead of trying to
    salvage it
  - wrapper installs prefix-native `d3dx9_41` and mirrors the 32-bit DLL next to
    the extracted benchmark binary
