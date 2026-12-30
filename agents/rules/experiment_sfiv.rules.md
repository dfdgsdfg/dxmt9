---
description: Reproducible Street Fighter IV D3D9 benchmark lane and evidence rules
paths:
  - "experiments/launchers/app-d3d9-sfiv-benchmark.sh"
  - "experiments/output/app-d3d9-sfiv-benchmark-*/**"
alwaysApply: false
---

# Street Fighter IV Experiment Rules

This rule covers the external Street Fighter IV Benchmark as a D3D9 workload.
It is a catalogue experiment, not a Wine conformance oracle. Wine runtime and
WSI eligibility are defined by [`test_wild.rules.md`](test_wild.rules.md); this
file fixes the SFIV-specific run and measurement contract.

## Canonical invocation

Use only the consolidated runner. The launcher selects the startup path and
the runner owns prefix bootstrap, DLL staging, logging, capture, and
`result.json`:

```sh
bash scripts/build_apps/build_tool-winctl.sh
DXMT9_EXPERIMENT_PROFILE=perf \
  scripts/run_python.sh scripts/run_apps/run_experiment.py run \
  app-d3d9-sfiv-benchmark --output-suffix sfiv-perf-20260826
```

The binary is the externally-installed
`experiments/apps_3rd/app-d3d9-sfiv-benchmark/.../StreetFighterIV_Benchmark.exe`
payload, exposed through the catalogue prefix's `D:` junction. Use
`--binary /absolute/path/to/StreetFighterIV_Benchmark.exe` only for an
intentional alternate install and keep the resulting path in the artifact.
Do not add a hardcoded Wine root or resurrect the removed per-app wrapper.

The catalogue default is `hadron-0.4.1` with an ARM64 Wine host,
FEX and the x86 helper. The launcher passes `-nojit` once on the auto,
menu and direct paths. This records the process argument only. Confirm the
manifest identity, `result.json:wine`, `result.json:wsi.layer_acquisition`,
and the staged-artifact hashes. Keep the desktop unlocked and use the same Wine root for both sides of
an A/B comparison. Follow [`test_wild.rules.md`](test_wild.rules.md) for the
runtime probe and the small bridge sanity test.

## Profile and lane shape

SFIV has one catalogue benchmark lane. The launcher logs `[sfiv] launch=`
and defaults to `DXMT9_SFIV_LAUNCH=auto`, which starts the benchmark through
the [title menu](#result-screen-check). The catalogue's 25-second capture
delay and 50-second timeout are for a short run. Allow more time to capture
the score. Set `DXMT9_SFIV_LAUNCH=direct` to reproduce historical short runs
with `-benchmark`. Keep the startup path fixed when comparing runs and
exclude menu time from scene samples.
There is no `DXMT9_3DMARK*_LANE` selector and no scene-by-scene CLI preset.
`result.json:benchmark_lane` is consequently absent for SFIV; do not infer a
3DMark lane from a SFIV log.

The SFIV launcher requests 1280×800 in `[DISPLAY]` in the active Wine profile
and saves the requested configuration in `sfiv-requested.ini`. This is an
inherent benchmark setting, not a resolution override. Check `present_src`,
`present_dst` and the game overlay for the actual size. Wine can expose a
different set of display modes across builds. The catalogue defaults to
a request for MSYNC with `WINEMSYNC=1` and `WINEESYNC=0`. Explicit caller
values take precedence. Check for `msync: up and running.` in the log.
When the message is absent, report activation as unconfirmed.

Use the `perf` profile for FPS:

```sh
DXMT9_EXPERIMENT_PROFILE=perf \
DXMT9_PERF_FRAME_SAMPLING=1 \
  scripts/run_python.sh scripts/run_apps/run_experiment.py run \
  app-d3d9-sfiv-benchmark --output-suffix sfiv-frame-sampling-20260826
```

The profile records effective validation, logging, perf-counter, and
WINEDEBUG settings in `result.json:profile`. A `debug` run is for diagnosis,
not for a performance baseline. The catalogue timeout is allowed because the
benchmark can leave a final UI/result state after its useful frame interval;
report `timed_out`, process elapsed time, and the actual sampled interval
instead of hiding the timeout.

## Result screen check

The direct switch can skip UI initialization needed by the result screen.
On the reviewed x86 benchmark, dxmt9, WineD3D and DXVK/KosmicKrisp all
logged a read from `00000048` at `004C4F8E` on that transition. DXVK
reached the fault after about 636 seconds, beyond the earlier 300-second
limit. On Sikarugir 11 the title path
loaded the navigation UI and reached the score with the same dxmt9 binaries,
display settings and Battle + Demo preset. Do not use direct launch to
qualify a final score.

For unattended runs build the helper once and use `auto`. For example, on a
machine that reaches the score within 285 seconds, run the following with a
fresh output suffix and the same Wine selection as the control.

```sh
bash scripts/build_apps/build_tool-winctl.sh
DXMT9_SFIV_LAUNCH=auto DXMT9_EXPERIMENT_PROFILE=perf DXMT9_PERF_FRAME_SAMPLING=1 \
  scripts/run_python.sh scripts/run_apps/run_experiment.py run app-d3d9-sfiv-benchmark \
  --capture-delay-sec 285 --timeout 16 --output-suffix "sfiv-score-$(date +%s)"
```

`auto` runs without `-benchmark`. After the window appears it waits 14 seconds
and sends one Enter only to a unique foreground Wine window matching the
title and executable in that prefix. Leave Start Benchmark selected. Check
`[sfiv] menu-enter=sent` in the log. It confirms input delivery only.
Once the benchmark reaches the result screen (`BmResult`, detected from
`[dxmt9-perf]` snapshots settling at ~33.0 draws/frame after `present_encoded >= 5000`),
`auto` mode automatically presses `X` (`VK_X = 0x58` via `tool-winctl sendkey`),
drives the English Wine `"Save As"` dialog (`LC_ALL=en_US.UTF-8`), writes a unique
file under `drive_c/`, copies it atomically to `<output_dir>/sfiv_result.txt`,
and deletes the temporary `drive_c/` copy. Control this behavior with:

- `DXMT9_SFIV_SAVE_RESULT` (default `1` in `auto` mode; `0` disables auto-save).
- `DXMT9_SFIV_CLOSE_AFTER_SAVE` (default `0` so `run_experiment.py` can capture
  `actual.png` at `--capture-delay-sec`; `1` closes the window after saving).
- `DXMT9_SFIV_SAVE_DELAY_SEC` (optional positive-integer wait override; when
  unset, uses `[dxmt9-perf]` detection with a 150-second fallback when perf
  counters are absent).
- `DXMT9_SFIV_SAVE_TIMEOUT_SEC` (default `600`, valid range `1..7200`).

If the window is not in the foreground when `BmResult` is detected, the helper
logs `[sfiv-result] status=skipped reason=window-not-foreground` without failing
the run. Any `[sfiv-result] status=fail` marker is treated as a log failure.
If the title takes longer or focus changes, use `DXMT9_SFIV_LAUNCH=menu`
and select Start Benchmark manually. The capture delay starts at process
launch and the timeout starts after capture. Verify the score, average and
rank in `actual.png` and, when saved, in `sfiv_result.txt` /
`result.json:sfiv_result`. A timeout or a successful input event alone cannot
establish that the game reached its result screen.

## FPS extraction and validity

SFIV does not expose an authoritative `.3dr` result through this launcher.
When auto-save captures `sfiv_result.txt`, `run_experiment.py` parses `SCORE:`
and `AVERAGE:` into `result.json:sfiv_result` and mirrors them into
`performance.sfiv_score` / `performance.sfiv_average_fps` without overwriting
`performance.fps`. Report the game's final AVERAGE separately from renderer
frame sampling.
Treat positive `wall_ms` `[dxmt9-perf-frame]` records in `dxmt9.log` as the
renderer-side observation and compute:

```text
sampled FPS = number of positive-wall samples × 1000
              ÷ sum of their wall_ms
```

Exclude the bootstrap `frame=0 wall_ms=0` record and any incomplete/zero-wall
records. Keep the exact sample count and wall sum in the report. The runner's
`result.json:performance.fps` is only a process-elapsed estimate and normally
does not contain the SFIV benchmark FPS; it must not be substituted silently.

For each run, retain and inspect:

```sh
jq '{status,returncode,timed_out,performance,profile,wine,wsi,
    staged_build,failures,dxmt9_perf_counters,dxmt9_pe_recorder_counters}' \
  experiments/output/app-d3d9-sfiv-benchmark-<suffix>/result.json
rg -n '\[dxmt9-perf-frame\]|gpu_command_buffer_errors|DXMT9_ASSERT|validation error' \
  experiments/output/app-d3d9-sfiv-benchmark-<suffix>/dxmt9.log
```

A valid performance point has a recorded `perf` profile, successful WSI
acquisition/ABI handshake, non-black output when capture is requested, zero
GPU command-buffer errors, zero command-chunk rejects, and no pipeline/library
failure that skips draws. A process timeout is not by itself a renderer
failure when the catalogue allows it, but a run without a usable positive-wall
sample interval is not an FPS result.

The runner treats `wine: Unhandled page fault` as a log failure even when
the timeout is allowed. Check older `pass` reports against the log because
Wine can leave its debugger open until the allowed timeout. Identify
pre-fault samples explicitly. For direct-launch comparisons with the 14,000-sample
MSYNC runs, use the first 14,000 positive intervals and report the full
interval separately.

## Comparing SFIV runs

Use identical binary, Wine manifest entry, display settings, renderer mode,
profile, build/staging identity, and sampling policy. Prefer interleaved or
paired runs when testing a change; one warm-up observation and one candidate
does not establish a win. Report both sampled average and, when available, the
median steady-frame FPS because a long shader or present tail can pull the
average down while the frame body remains unchanged. A single-run delta is a
spot check only; do not label it a regression or improvement without repeated
runs and a stated noise band.

SFIV is currently a useful producer/pacing and full-screen shader workload,
not proof of 3DMark scene behavior. Its benchmark result can be CPU/pacing-tail
dominated even when individual Metal command buffers are short. When
investigating that distinction, pair the normal frame-sampling run with an
explicitly documented no-gputrace diagnostic; do not enable heavy encoder,
shader-dump, or GPU-capture instrumentation on the baseline itself.

## Artifact and `.3dr` policy

The run directory is
`experiments/output/app-d3d9-sfiv-benchmark-<suffix>/`. Preserve
`result.json`, `dxmt9.log`, `sfiv_result.txt` when saved, `actual.png`/`actual.bmp`
when captured, and the staged-build identity together. `sfiv_result.txt` is
parsed separately from `.3dr` discovery; the generic runner's `.3dr` discovery
must remain scoped to products that request a result file, and SFIV must not be
declared to have a benchmark-owned `.3dr` merely because another workload's
file is present in its prefix or working directory.
