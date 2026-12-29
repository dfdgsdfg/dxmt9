---
name: wine-prefix
description: Create, APFS Copy-on-Write clone from per-runtime base templates, rebuild, enforce RetinaMode=N on, stage dxmt9/dxca/d3dx9 binaries into, and audit qualified Wine prefixes for dxmt9 experiments. Use whenever creating a new game/benchmark prefix, initializing a _base template, fixing Retina scaling across prefixes, verifying DLL/unixlib parity, or preparing a Windows D3D9 title under Hadron ARM64 WoW64 or Sikarugir x86_64.
---

# Wine prefix creation and maintenance

Manage persistent dxmt9 Wine prefixes through the repository's manifest and
bootstrap helpers so every prefix stays aligned with
[`agents/rules/test_wild.rules.md`](../../rules/test_wild.rules.md) and
`specs/experiments/runtime/{requirements,spec}.md`. Run commands from the
repository root and execute Python only through `scripts/run_python.sh`.

## Choose the route

| Task | Command |
|---|---|
| Initialize or rebuild a clean `_base` CoW template | `scripts/run_python.sh agents/skills/wine-prefix/scripts/setup_prefix.py init-base [--wine-id <id>] [--rebuild]` |
| Create or rebuild a game/benchmark prefix (APFS CoW by default) | `scripts/run_python.sh agents/skills/wine-prefix/scripts/setup_prefix.py create --name <app-id> [options]` |
| Force `RetinaMode=N` across one or all prefixes | `scripts/run_python.sh agents/skills/wine-prefix/scripts/setup_prefix.py enforce-retina (--all \| --prefix <dir>)` |
| Audit `RetinaMode`, symlinks, `dxmt9`, and `dxca` parity | `scripts/run_python.sh agents/skills/wine-prefix/scripts/setup_prefix.py audit (--all \| --prefix <dir>) [--check-dxmt9]` |
| Run a registered catalogue experiment (uses APFS CoW on new/rebuilt prefixes) | `scripts/run_python.sh scripts/run_apps/run_experiment.py run <app-id>` |

## Core invariants and pitfalls

1. **Qualified runtimes only.** Default to `hadron-0.4.1` (ARM64 Wine + FEX
   WoW64, prefixes under `experiments/prefixs/hadron-0.4.1/<app-id>/`) or a
   qualified alternative from `experiments/wine/manifest.toml` such as
   `sikarugir-cx-24.0.7`. `setup_prefix.py create` calls `validate_wsi_spawn()`
   to fail closed on stripped Heroic Wine builds or CrossOver.
2. **Default to APFS Copy-on-Write (`cp -c -R -P -p` / `clonefile(2)`) from a clean per-runtime `_base` template.**
   - Canonical base-template paths live on the same APFS volume as experiment
     prefixes: `experiments/prefixs/<wine-id>/_base` for ARM64 runtimes and
     `experiments/prefixs/_base-<wine-id>` for x86_64 runtimes (computed by
     `scripts/wine/bootstrap_prefix.py` `base_prefix_for`).
   - Creating a new prefix via `setup_prefix.py create` or `run_experiment.py`
     initializes `_base` on demand (or ahead of time via `init-base`) with
     `wineboot --init`, `RetinaMode=N`, and `wineserver -w` quiescence, writes
     the `.dxmt9-base-prefix.json` marker, and atomically clones `_base` into
     the app prefix before stripping the marker and wiring `dosdevices/<drive>:`.
   - Never stage `dxmt9`/`dxca` DLLs, attach app drive links, or launch games
     inside `_base`. Keep `_base` pure Wine so every clone starts clean.
   - Each CoW clone receives a new directory inode, isolating Wine's
     `wineserver` socket (keyed by `(st_dev, st_ino)`) while sharing unmodified
     file blocks on disk (saving ~1+ GB and 15-90 s per new prefix).
   - APFS cloning requires source and destination on the same macOS APFS
     volume. Prefix creation falls back to direct `wineboot --init` on non-APFS
     volumes or when `--no-cow` / `--no-cow-prefix` is passed. Use
     `--rebuild-base` / `--rebuild-base-prefix` after upgrading a Wine root.
   - Pass `--clone-game` with `--game-dir` (optionally paired with
     `--subdir-link`) when write isolation for a game directory is needed
     without duplicating blocks; `--clone-game` fails closed if source and
     target are not on the same APFS volume.
3. **Default `RetinaMode=N` (1x logical sizing).** Without
   `HKCU\Software\Wine\Mac Driver\RetinaMode="N"`, macOS Retina scaling halves
   windowed/borderless point sizes or doubles backbuffer pixels (e.g.
   `2880x1800` instead of `1440x900`). Keep `RetinaMode=N` unless a test
   explicitly opts into `--retina-mode`.
4. **Flush Wine registry writes and handle non-UTF-8 output.** Always run
   `wineserver -w` after `wine reg add` so `user.reg` is flushed before exiting
   or verifying (`scripts/wine/bootstrap_prefix.py` `ensure_mac_driver_retina_mode`
   handles this). Decode subprocess output with `encoding="utf-8",
   errors="replace"` because Korean/localized Windows codepages emit non-UTF-8
   bytes from `reg.exe`.
5. **Suppress interactive Mono/Gecko dialogs.** Set
   `WINEDLLOVERRIDES="mscoree,mshtml,winemenubuilder.exe=d"` during prefix
   bootstrap and registry updates so headless runs never hang waiting on modal
   prompts.
6. **Preserve Hadron ARM64 environment variables.** Any manual `wine` or
   `wineserver` invocation against `hadron-0.4.1` must set
   `DYLD_FALLBACK_LIBRARY_PATH="$WINE_ROOT/ext/lib"`,
   `DYLD_LIBRARY_PATH="$WINE_ROOT/lib/wine/aarch64-unix"`, `WINEARCH=win64`,
   `WINEMSYNC=0`, `WINEESYNC=0`, `FEX_DISKCACHE=1`, and
   `FEX_X87REDUCEDPRECISION=1` (provided by `WineEntry.runtime_env()`).
7. **Avoid bare drive roots for engines sensitive to `FindFirstFile("D:\\")`.**
   Some engines (for example Supreme Commander: Forged Alliance's
   `SupComDataPath.lua`) mount `InitFileDir\..`, which becomes `D:\` when
   launched from `dosdevices/d:`. Pass `--subdir-link Games/<Name>` so the game
   resolves under `C:\Games\<Name>\...` instead of a bare drive root.
8. **Stage `dxmt9` and `dxca` in lockstep with ad-hoc codesigning.**
   - `dxmt9`: `setup_prefix.py create` calls
     `scripts/install/install_heroic_wine.sh` (`--arch arm64 --wow64-only` on
     Hadron). Verify `abi-hash handshake OK`, matching `d3d9.dll` /
     `winemetal_dxmt9.dll` SHA-256 hashes, and valid `codesign -v` on
     `winemetal_dxmt9.so`.
   - `dxca`: when `--stage-dxca` is used (or `winedxca.dll` exists in
     `syswow64`), ensure `winedxca.so` exists in `lib/wine/aarch64-unix/` and
     passes `codesign -v`; otherwise Wine fails to load it with `0xc0000135`.
9. **Shared launcher defaults.** Experiment launchers under
   `experiments/launchers/` source `common.sh`, which configures Hadron env
   vars and defaults `MTL_HUD_ENABLED=1` with `DXMT9_CONFIG="dxmt9.hudDetail=Full"`.

## Examples

Initialize or refresh the clean Hadron `_base` template prefix:

```sh
scripts/run_python.sh agents/skills/wine-prefix/scripts/setup_prefix.py init-base \
  --wine-id hadron-0.4.1
```

Dry-run a new Hadron prefix (APFS CoW from `_base` enabled by default) with a
subdirectory junction, `dxca`, and `d3dx9`:

```sh
scripts/run_python.sh agents/skills/wine-prefix/scripts/setup_prefix.py create \
  --name app-d3d9-supcom-fa \
  --wine-id hadron-0.4.1 \
  --game-dir "$HOME/Games/_Heroic/Supreme Commander Forged Alliance/Supreme Commander Forged Alliance" \
  --subdir-link Games/SupComFA \
  --stage-dxca \
  --d3dx9 d3dx9_31.dll,d3dx9_35.dll \
  --dry-run
```

Create a prefix with a write-isolated APFS CoW game clone under `drive_c/`:

```sh
scripts/run_python.sh agents/skills/wine-prefix/scripts/setup_prefix.py create \
  --name app-d3d9-demo \
  --wine-id hadron-0.4.1 \
  --game-dir "$HOME/Games/Demo" \
  --subdir-link Games/Demo \
  --clone-game
```

Opt out of APFS CoW and run a direct `wineboot --init`:

```sh
scripts/run_python.sh agents/skills/wine-prefix/scripts/setup_prefix.py create \
  --name app-d3d9-demo \
  --wine-id hadron-0.4.1 \
  --no-cow
```

Enforce `RetinaMode=N` across all prefixes under `experiments/prefixs/`:

```sh
scripts/run_python.sh agents/skills/wine-prefix/scripts/setup_prefix.py enforce-retina --all
```

Audit all prefixes, or check full `dxmt9`/`dxca` parity on one prefix:

```sh
scripts/run_python.sh agents/skills/wine-prefix/scripts/setup_prefix.py audit --all
scripts/run_python.sh agents/skills/wine-prefix/scripts/setup_prefix.py audit \
  --prefix experiments/prefixs/hadron-0.4.1/app-d3d9-supcom-fa \
  --check-dxmt9
```

## Verification

- Helper unit tests: `meson test -C build dxmt9-wine-prefix-skill-spec`
- Bootstrap/Hadron tests: `meson test -C build dxmt9-hadron-benchmarks`
- Always run `audit --all` after bulk prefix updates and `audit --prefix <dir> --check-dxmt9` after staging new builds.
