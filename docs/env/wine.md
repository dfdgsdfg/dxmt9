# dxmt9 Environment Variables — Cross-process / Wine / Apple-side

Part of the [`index.md`](index.md)
index (Wine, PE/unix bridge, repository experiment harnesses, and macOS / Metal
toolchain knobs). A flag is "set" when its value is a non-empty string that is
not `0`, unless documented otherwise. See the index for global notes.

## Cross-process / Wine

These are used by Wine, the PE/unix bridge, or repository experiment
harnesses:

| Var | Purpose |
|---|---|
| `DXMT9_SFIV_LAUNCH` | SFIV launcher only. `auto` (default) starts the benchmark from the title menu using `tool-winctl`. Use `menu` for manual selection or `direct` for historical short runs with `-benchmark`. See [SFIV](../../agents/rules/experiment_sfiv.rules.md#result-screen-check). |
| `DXMT9_STKCOP_SND_TARGETS` | STALKER harness-only audio source cap, integer 4–32. Unset preserves preset. Changes audio quality; label controlled comparisons separately. Launcher locks/restores shared configs and records requested/post-run files; actual allocation requires diagnostic verification. |
| `DXMT9_WINEMETAL_SO` | Explicit `winemetal_dxmt9.so` provider path for app-local bridge loading |
| `DXMT9_ALLOW_RUNTIME_PROVIDER_FALLBACK` | Allow legacy runtime-by-name provider fallback |
| `DXMT9_WINE_METAL_SURFACE_PROTOCOL` / `DXMT9_WINE_MANIFEST_ID` | Harness-owned Wine WSI declaration and resolved manifest identity. Only `legacy-macdrv-symbols:<runtime-id>` whose suffix equals `DXMT9_WINE_MANIFEST_ID` qualifies the legacy aggregate-table fallback; `extescape-v1` remains gated by `QUERYESCSUPPORT`. The harness clears inherited values when no manifest entry is resolved |
| `DXMT9_EXPERIMENT_WINE_DLLOVERRIDES` | Wine `WINEDLLOVERRIDES` snippet for the experiment harness |
| `DXMT9_EXPERIMENT_FOREGROUND` | macOS experiment harness Desktop-1 Space exit and Wine window foregrounding (`auto`, `on`, or `off`; default `auto`). When `auto`, enables on macOS for Wine experiments (`requires_wine=true`, non-dry-run) using a single native Swift watcher subprocess (`AppKit`/`CoreGraphics`/`AXUIElement`) and records events in `result.json:foreground`. Override per run with `--foreground`. |
| `DXMT9_EXPERIMENT_RESTORE_FOCUS` | Set to `0` (`false`/`off`) to keep focus on Wine instead of reactivating the previously frontmost macOS app on exit (default `1`). Override per run with `--no-restore-focus`. |
| `DXCA_ROOT` | dxca checkout containing `scripts/wine/stage_dxca.py` and matching Unix, x86 and ARM64X or x64 builds. Defaults to `../sg/dxca` relative to the dxmt9 checkout. |
| `DXMT9_EXPERIMENT_SKIP_DXCA_STAGE` | Set to `1` to reuse installed audio DLLs. Skipping staging preserves Wine DLL overrides and previously installed files. |
| `DXMT9_SUPCOM_FA_NOMOVIE` | Forged Alliance skips the startup movies by default. The launcher seeds `dxmt9-skip-intro.prefs` once from the prefix's `Game.prefs` when available and sets `movie.nologo`. Settings persist independently in this profile. Set `0` to use the game's normal profile and intro settings. An explicit `/prefs` in `DXMT9_SUPCOM_FA_EXTRA` takes precedence. Avoid `/nomovie` because the splash screen waits for video playback to finish. |
| `DXMT9_DM_USE_DXCA`, `DXMT9_FLATOUT2_USE_DXCA`, `DXMT9_OBLIVION_USE_DXCA`, `DXMT9_SUPCOM_FA_USE_DXCA`, `DXMT9_STKCOP_USE_DXCA`, `DXMT9_HEAVEN_USE_DXCA` | Set to `0` to skip dxca staging for one launcher. SupCom stages XAudio2, X3DAudio and XACT 2.9 to load its sound banks. |
| `DXMT9_HEAVEN_SOUND_APP` | Heaven keeps its silent benchmark default (`null`). Set `openal` or `xaudio2` to test the corresponding builtin audio backend instead of the bundled DLLs. |
| `DXMT9_EXPERIMENT_WINE_ID` | Select a Wine manifest entry for experiment runs |
| `DXMT9_EXPERIMENT_CX_BOTTLE` | Select a CrossOver bottle for experiment launchers |
| `DXMT9_EXPERIMENT_PROFILE` | Select the experiment runtime profile (`debug` / `perf`); `perf` selects the shared perf-path runtime defaults, while keeping `DXMT9_OPTIMIZE_OPAQUE_DEPTH_INDEX_CACHE=0` unless explicitly opted in. The index-reorder default was separated from offload after a dynamic-index STALKER workload exposed dominant rejected-candidate CPU cost. Caller env always overrides, and `run_3dmark05_perf_probe.sh` pins experiment values explicitly for recipe determinism. Falls back to `DXMT9_PROFILE`, then **`perf`** (default since 2026-07-29). `debug` is the explicit opt-in for diagnosing a wild failure: it enables the Metal validation layer (`DXMT9_VALIDATE=1`) and debug-level logging with `WINEDEBUG` unset, which costs `3.2x` on `sampled_avg_fps` (SFIV: `13.5` vs `43.0`) and `5.3x` on the steady-body median (`11.3` vs `59.7`), with a `619 MB`-to-`1.1 GB` log against `22 MB` — the older "roughly 4x (`11.3` vs `43.0`)" line compared a median against an average and understated the median cost; see `agents/rules/test_wild.rules.md` — it is **not** a performance-measurement configuration. The resolved profile, its source variable, and the effective validate/log-level/WINEDEBUG/perf-counter values are recorded by the launcher as `[experiment] profile: ...` and land in `result.json:profile` plus the `3dmark05-perf-summary.md` header, so any measurement states the configuration it ran under |
| `DXMT9_3DMARK05_DIRECT` | Use the direct-prefix 3DMark05 launcher path instead of the supervised `run_experiment.py` flow |
| `DXMT9_3DMARK05_LOG` | Log path for the direct 3DMark05 launcher path |
| `DXMT9_3DMARK06_LANE` | Canonical reusable 3DMark06 selection: `gt1`, `gt2`, `sm2`, `hdr1`, `hdr2`, `hdr`, `graphics`, `cpu1`, `cpu2`, `cpu`, `score`, `feature`, `batch`, or `all`. The launcher appends the standard headless flags and records the resolved identity in `result.json:benchmark_lane`. Per-test selection still requires edition qualification | `gt1` |
| `DXMT9_3DMARK06_ARGS` / `DXMT9_3DMARK06_RESULT_FILE` | Override the complete 3DMark06 argument string and optionally append the final positional `.3dr` result path. A raw override takes precedence over `DXMT9_3DMARK06_LANE`, receives no automatic headless suffix, and is recorded as lane `custom`. An explicit result path is preserved; when unset for a catalogue run, `run_experiment.py` injects a unique basename and records/copies any created or modified regular `.3dr` under the run artifact |
| `DXMT9_3DMARK06_REQUIRE_UNLOCKED` / `DXMT9_3DMARK06_AUTO_ENTER` / `DXMT9_3DMARK06_ENTER_DELAY_SEC` / `DXMT9_3DMARK06_ENTER_COUNT` / `DXMT9_3DMARK06_ENTER_INTERVAL_SEC` / `DXMT9_3DMARK06_FOCUS_KEEPALIVE_SEC` | 3DMark06 GUI-session guard and optional foreground/Enter fallback. The unlocked-session guard defaults on; the unqualified synthetic Enter fallback defaults off and is enabled with `DXMT9_3DMARK06_AUTO_ENTER=1` |
| `DXMT9_3DMARK06_AUTORUN` / `DXMT9_3DMARK06_AUTORUN_SETTLE_SEC` / `DXMT9_3DMARK06_AUTORUN_ATTEMPTS` | The catalogue enables the Advanced Edition GUI helper. It checks the visible 1280×800 setting before Run. Defaults are 3 seconds to settle and up to 12 Run-button attempts. Set autorun to `0` for manual inspection. |
| `DXMT9_3DMARK06_SAVE_TIMEOUT_SEC` | Wait 1–7200 seconds (default 900) for the score window on autoruns with an explicit `C:\<safe-basename>.3dr` request. The outer runner timeout still applies. |
| `DXMT9_3DMARK06_DRY_RUN` | Print the resolved 3DMark06 binary, working directory, arguments, and Wine command without staging or launching |
| `DXMT9_ASSERT` | Enable runtime assertions in experiment runs |
| `DXMT9_CONFORMANCE_DLLOVERRIDES` / `DXMT9_CONFORMANCE_WINEMETAL_SO` | `run_d3d9_conformance.py` overrides for the Wine `WINEDLLOVERRIDES` snippet and the explicit `winemetal_dxmt9.so` provider path |
| `DXMT9_TEST_DRAW_PARENT_GROUPS` / `DXMT9_TEST_DRAW_PARENT_WARM_GROUPS` / `DXMT9_TEST_DRAW_PARENT_TRACE` | Test-only public-COM draw-parent fixture controls, not renderer policy. Measured groups default to 512 (1–8192), warm groups to 8 (0–128), trace to 0 (0/1). Each group has 32 iterations. Use `run_pe_draw_parent_economy.py` to separate observer-disabled timing from short recorder-boundary traces; invalid/out-of-range values reject the fixture. |
| `DXMT9_TEST_DRAW_PARENT_GROUP_DETAIL` | Test-only default-off (0/1) group and drain-tail diagnostic, selected by `run_pe_draw_parent_economy.py --group-detail`. Preserves warm/measured samples and unfiltered sums under schema 2; extra tail clocks/buffering are not aggregate-timing parity. See R-BENCH-7.5. |
| `DXMT9_TEST_DRAW_PARENT_TAIL_DETAIL` | Test-only default-off (0/1), requires group detail. `run_pe_draw_parent_economy.py --tail-detail` enables both and emits schema 3 with separate EndScene/Issue/GetData scopes plus a conserving remainder. It does not change production query/pacing policy. See R-BENCH-7.6. |
| `DXMT9_TEST_DRAW_PARENT_COMPLETION_WINDOW` | Test-only 1–64 groups per completion, default 1. `run_pe_draw_parent_economy.py --completion-window N` enables schema 4 and group/tail detail when N > 1. Warm and measured phases each drain their final partial window; interior groups retain EndScene but omit event Issue/GetData. Direct fixture use requires both detail flags when N > 1. Invalid values reject. This calibrates fixture pacing, not production query policy or PE CPU savings. See R-BENCH-7.7. |
| `DXMT9_EXPERIMENT_WINE_HOST_ARCH` | The runner supplies the resolved manifest host architecture. ARM64 selects `aarch64-unix`, FEX WoW64 and the x86 GUI helper. |
| `FEX_DYNAMICL1CACHE` | FEX `DynamicL1Cache` control passed to the Wine child. The Hadron benchmark suite defaults to `0` (`--fex-l1 fixed`), `--fex-l1 adaptive` passes `1`, and `--fex-l1 default` unsets it so FEX's configured default applies. The suite filters caller `FEX_*` variables before launch. `result.json:launcher_env` records the delivered value (or `null` when unset); this confirms environment delivery, not FEX runtime activation. Other Wine apps receive no new default. |
| `FEX_X87REDUCEDPRECISION` | FEX x87 reduced-precision toggle passed to ARM64/Hadron Wine harnesses. Defaults to `1` in `scripts/wine/resolve.py` and `experiments/launchers/common.sh` to avoid software 80-bit x87 emulation overhead and audio stuttering under FEX WoW64; explicit caller values (`0` / `1`) override the default, and `result.json:launcher_env` records the delivered value. |
| `DXMT9_EXPERIMENT_FEX_L1_REQUESTED` | Internal `run_d3d9_benchmarks.py` → `run_experiment.py` metadata for the selected FEX L1 mode. The launcher checks it against the Hadron ARM64/x86 runtime and `FEX_DYNAMICL1CACHE`, records request and delivered value in `result.json`, then removes this marker before spawning Wine. Not a user override. |
| `DXMT9_EXPERIMENT_BINARY` / `DXMT9_EXPERIMENT_LOG` / `DXMT9_EXPERIMENT_NAME` / `DXMT9_EXPERIMENT_OUTPUT_DIR` / `DXMT9_EXPERIMENT_PREFIX` / `DXMT9_EXPERIMENT_PE_BUILD_DIR` / `DXMT9_EXPERIMENT_RUNTIME_PE_BUILD_DIR` / `DXMT9_EXPERIMENT_UNIX_BUILD_DIR` / `DXMT9_EXPERIMENT_WOW64_PE_BUILD_DIR` / `DXMT9_EXPERIMENT_WOW64_RUNTIME_PE_BUILD_DIR` / `DXMT9_EXPERIMENT_WINE_BIN` / `DXMT9_EXPERIMENT_WINE_ROOT` / `DXMT9_EXPERIMENT_SKIP_STAGE` | Internal `run_experiment.py` → launcher plumbing (app name/binary/prefix, staged PE/unix/wow64 build dirs, Wine bin/root, output/log paths, stage-skip flag). Set by the harness, not user knobs |
| `DXMT9_VALIDATE` | Enable validation-layer setup in experiment launchers |
| `DXMT9_UPSTREAM_ROOT` | Upstream shader-corpus checkout used by sync/drift tools |
| `DXMT9_UPSTREAM_COMMIT` | Upstream shader-corpus commit override used by sync/drift tools |
| `DXMT9_UPSTREAM_URL` | Upstream shader-corpus provenance URL override |
| `DXMT9_ORACLE_DATE` | Shader-corpus oracle provenance date override |

## Apple-side (not honored by dxmt9 directly)

These are macOS / Metal toolchain knobs you may want set for a debug
session even though dxmt9 itself does not read them:

| Var | Purpose |
|---|---|
| `MTL_DEBUG_LAYER` | Enable Metal Validation Layer |
| `MTL_HUD_ENABLED` | Built-in Metal HUD overlay |
| `MTL_SHADER_VALIDATION` | Shader validation pass |
