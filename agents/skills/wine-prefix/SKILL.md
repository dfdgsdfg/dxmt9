---
name: wine-prefix
description: Create, rebuild, enforce RetinaMode=N on, stage dxmt9/dxca/d3dx9 binaries into, and audit qualified Wine prefixes for dxmt9 experiments. Use whenever creating a new game/benchmark prefix, fixing Retina scaling across prefixes, verifying DLL/unixlib parity, or preparing a Windows D3D9 title under Hadron ARM64 WoW64 or Sikarugir x86_64.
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
| Create or rebuild a game/benchmark prefix | `scripts/run_python.sh agents/skills/wine-prefix/scripts/setup_prefix.py create --name <app-id> [options]` |
| Force `RetinaMode=N` across one or all prefixes | `scripts/run_python.sh agents/skills/wine-prefix/scripts/setup_prefix.py enforce-retina (--all \| --prefix <dir>)` |
| Audit `RetinaMode`, symlinks, `dxmt9`, and `dxca` parity | `scripts/run_python.sh agents/skills/wine-prefix/scripts/setup_prefix.py audit (--all \| --prefix <dir>) [--check-dxmt9]` |
| Run a registered catalogue experiment | `scripts/run_python.sh scripts/run_apps/run_experiment.py run <app-id>` |

## Core invariants and pitfalls

1. **Qualified runtimes only.** Default to `hadron-0.4.1` (ARM64 Wine + FEX
   WoW64, prefixes under `experiments/prefixs/hadron-0.4.1/<app-id>/`) or a
   qualified alternative from `experiments/wine/manifest.toml` such as
   `sikarugir-cx-24.0.7`. `setup_prefix.py create` calls `validate_wsi_spawn()`
   to fail closed on stripped Heroic Wine builds or CrossOver.
2. **Default `RetinaMode=N` (1x logical sizing).** Without
   `HKCU\Software\Wine\Mac Driver\RetinaMode="N"`, macOS Retina scaling halves
   windowed/borderless point sizes or doubles backbuffer pixels (e.g.
   `2880x1800` instead of `1440x900`). Keep `RetinaMode=N` unless a test
   explicitly opts into `--retina-mode`.
3. **Flush Wine registry writes and handle non-UTF-8 output.** Always run
   `wineserver -w` after `wine reg add` so `user.reg` is flushed before exiting
   or verifying (`scripts/wine/bootstrap_prefix.py:ensure_mac_driver_retina_mode`
   handles this). Decode subprocess output with `encoding="utf-8",
   errors="replace"` because Korean/localized Windows codepages emit non-UTF-8
   bytes from `reg.exe`.
4. **Suppress interactive Mono/Gecko dialogs.** Set
   `WINEDLLOVERRIDES="mscoree,mshtml,winemenubuilder.exe=d"` during prefix
   bootstrap and registry updates so headless runs never hang waiting on modal
   prompts.
5. **Preserve Hadron ARM64 environment variables.** Any manual `wine` or
   `wineserver` invocation against `hadron-0.4.1` must set
   `DYLD_FALLBACK_LIBRARY_PATH="$WINE_ROOT/ext/lib"`,
   `DYLD_LIBRARY_PATH="$WINE_ROOT/lib/wine/aarch64-unix"`, `WINEARCH=win64`,
   `WINEMSYNC=0`, `WINEESYNC=0`, `FEX_DISKCACHE=1`, and
   `FEX_X87REDUCEDPRECISION=1` (provided by `WineEntry.runtime_env()`).
6. **Avoid bare drive roots for engines sensitive to `FindFirstFile("D:\\")`.**
   Some engines (for example Supreme Commander: Forged Alliance's
   `SupComDataPath.lua`) mount `InitFileDir\..`, which becomes `D:\` when
   launched from `dosdevices/d:`. Pass `--subdir-link Games/<Name>` so the game
   resolves under `C:\Games\<Name>\...` instead of a bare drive root.
7. **Stage `dxmt9` and `dxca` in lockstep with ad-hoc codesigning.**
   - `dxmt9`: `setup_prefix.py create` calls
     `scripts/install/install_heroic_wine.sh` (`--arch arm64 --wow64-only` on
     Hadron). Verify `abi-hash handshake OK`, matching `d3d9.dll` /
     `winemetal_dxmt9.dll` SHA-256 hashes, and valid `codesign -v` on
     `winemetal_dxmt9.so`.
   - `dxca`: when `--stage-dxca` is used (or `winedxca.dll` exists in
     `syswow64`), ensure `winedxca.so` exists in `lib/wine/aarch64-unix/` and
     passes `codesign -v`; otherwise Wine fails to load it with `0xc0000135`.
8. **Shared launcher defaults.** Experiment launchers under
   `experiments/launchers/` source `common.sh`, which configures Hadron env
   vars and defaults `MTL_HUD_ENABLED=1` with `DXMT9_CONFIG="dxmt9.hudDetail=Full"`.

## Examples

Dry-run a new Hadron prefix with a subdirectory junction, `dxca`, and `d3dx9`:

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
- Bootstrap/Hadron tests: `scripts/run_python.sh tests/scripts/test_hadron_benchmarks.py`
- Always run `audit --all` after bulk prefix updates and `audit --prefix <dir> --check-dxmt9` after staging new builds.
