# experiments/wine/

Operator workflow for the Wine root manifest used by wild experiments.

- **Manifest:** `manifest.toml` (committed). Lists every Wine root the harness may use.
- **Manifest schema:** `specs/experiments/assets/wine-manifest.schema.toml`.
- **Runtime spec:** `specs/experiments/runtime/{requirements,spec}.md`.
- **macdrv symbol-bridge spec:** `specs/winemetal/{requirements,spec}.md`. Authoritative for which Wine builds actually work and why.

## ARM64 Hadron for the external benchmarks

3DMark05, 3DMark06, SFIV and CoP use the pinned
[Hadron 0.4.1 release](https://github.com/Broyojo/hadron/releases/tag/v0.4.1).
The Wine host and Metal provider run natively on ARM64. FEX runs the x86
Windows executables through WoW64. This configuration uses the existing i386
builtin PE pair and the ARM64 Unix provider. See [build prerequisites](../../docs/build.md).

```sh
scripts/run_python.sh scripts/wine/install_wine.py --engine hadron-0.4.1
scripts/run_python.sh scripts/wine/resolve.py --list
```

For an offline install, append `--archive /path/to/Hadron-0.4.1.dmg` to
the installer command. The installer verifies the release SHA-256, app
signature, runtime BUILD-ID, `winemac.so` hash and exported
`_macdrv_functions`. It copies the runtime into
`experiments/wine/hadron-0.4.1/` and preserves the loader symlinks under
`dist/`. Reinstallation replaces the runtime and its staged files. Keep
Wine stopped during installation. The checked-in manifest already names it.

For a fresh release configuration, use the following commands from the repo
root with a configured i386 Wine build tree. The Wine build tools supply the
PE import libraries. The ARM64 provider links with the repository TAPI stubs.

```sh
export PATH="$PATH:$HOME/llvm-mingw/bin"
export SDKROOT="$(xcrun --show-sdk-path)"
meson setup build-arm64-builtin --native-file cross/arm64-macos.ini \
  --buildtype=release -Dbuild_tests=false -Dwine_unix_link_stubs=true \
  -Ddxmt9_perfetto=true -Db_lto=true -Db_lto_mode=thin
meson setup build-win32-x86-builtin --cross-file cross/i686-windows.ini \
  --buildtype=release -Dwine_builtin_dll=true -Dwine_build_path="$HOME/workspaces/wine-build-wow64" \
  -Db_lto=true -Db_lto_mode=thin
meson compile -C build-arm64-builtin
meson compile -C build-win32-x86-builtin
bash scripts/build_apps/build_tool-winctl.sh
```

Keep the external applications under `experiments/apps_3rd/<app-name>/`
at the binary paths in [CATALOGUE.toml](../CATALOGUE.toml). A fresh machine
needs its own application files, registrations and redistributables. To
create empty profiles before configuring them, run

```sh
for app in app-d3d9-3dmark05 app-d3d9-3dmark06 app-d3d9-sfiv-benchmark app-d3d9-stkcop-bench
do
  scripts/run_python.sh scripts/wine/bootstrap_prefix.py --wine-id hadron-0.4.1 --name "$app"
done
```

The profiles live under `experiments/prefixs/hadron-0.4.1/<app-name>/`.
The x86_64 Wine runtimes keep their existing per-app paths. Rebuilding a
prefix discards registry and profile settings. Keep the app payload separate.

| Application | Local prerequisites |
|---|---|
| 3DMark05 | Registered installation, x86 D3DX9 25–28 and D3DCompiler 43 |
| 3DMark06 | Registered Advanced Edition, x86 OpenAL32 and wrap_oal, D3DX9 28 and D3DCompiler 43 |
| SFIV | Battle + Demo, Loop off, x86 D3DX9 41 and D3DCompiler 43 |
| CoP | Standalone benchmark, four scene files, High preset and native D3DX9 24–43 plus D3DCompiler 42 in `redist/` |

Keep the 3DMark05 program in the `3DMark05/` subdirectory. Its path parser
rejects `D://3DMark05.exe` when the program sits at the drive root.
Use the x86 `syswow64` directory for the first three rows. Disable the
Futuremark tip of the day for unattended runs. The launcher applies
1280×800 and VSync off to SFIV. The 3DMark06 launcher limits dxmt9 modes to
16:10 and requires a visible 1280×800 selection before pressing Run.
3DMark05 stays at 1024×768 and CoP at 1280×720. Every benchmark receives
`-nojit` once. CoP reloads the selected scene command, so it also gets one
`-nojit` there. The temporary profiler hook reports the Lua global types and
skips the unavailable debug hook. The launcher restores the original files.
FEX remains enabled. Other games have no Lua-state check.

### Prepare or run the twelve scenes

```sh
scripts/run_python.sh scripts/run_suites/run_d3d9_benchmarks.py --dry-run
scripts/run_python.sh scripts/run_suites/run_d3d9_benchmarks.py --check
scripts/run_python.sh scripts/run_suites/run_d3d9_benchmarks.py --run --scene 06-gt2 --scene sfiv
scripts/run_python.sh scripts/run_suites/run_d3d9_benchmarks.py --run
# Explicit FEX DynamicL1Cache alternatives:
scripts/run_python.sh scripts/run_suites/run_d3d9_benchmarks.py --run --fex-l1 adaptive
scripts/run_python.sh scripts/run_suites/run_d3d9_benchmarks.py --run --fex-l1 default
```

The default prints the plan. `--check` verifies the local release, builds,
app installations, prefixes, registrations and helper without starting Wine.
It also reports runtime files the runner will refresh when staging.
Only `--run` starts the games. Leave the desktop unlocked and the SFIV title
in the foreground. Repeat `--scene` to select a subset for planning, input
checks or measurement. The suite preserves its normal order and rejects
duplicate selections or a combination with `--start-at`. Each selected
scene runs once through `run_experiment.py`, with
60 seconds between processes and no automatic retry. After an interrupted
pass, use a fresh tag with `--start-at 06-gt1` or the first remaining scene
to avoid repeating completed measurements. To reuse a temperature probe,
add `--sensors /path/to/helper`. The executable must print JSON with
`thermal_state` and readings in Celsius keyed by sensor names containing
`Sensor`. With `--check` the helper reads the sensors once. With `--run` the
suite waits up to 15 minutes before each launch for a nominal thermal state
and a maximum reading of 50 °C.

The benchmark suite sets `FEX_DYNAMICL1CACHE=0` by default (`--fex-l1 fixed`)
for the x86/FEX processes. Use `--fex-l1 adaptive` to pass `1`, or
`--fex-l1 default` to leave the variable unset and use FEX's configured
default. The pinned FEX [`DynamicL1Cache` config entry](https://github.com/FEX-Emu/FEX/blob/4f9c1f1e36443d22d7655477e34f51b95b685bf1/FEXCore/Source/Interface/Config/Config.json.in#L344)
defaults to `true`. The suite preflight checks that Hadron's bundled WoW64 FEX modules contain
the setting and `FEX_DYNAMICL1CACHE` environment key. The suite filters
inherited `FEX_*` variables, so a caller's shell setting cannot change the
selected mode. Plans, per-scene suite records and each run's `result.json`
record the requested mode and delivered environment value. This verifies
environment delivery. The harness does not observe whether FEX activated the
setting internally. Ordinary Wine apps do not receive a new DynamicL1Cache
default.

See `experiments/output/benchmarks-<tag>/` for inputs and per-scene records.
Each record links to the runner output. The suite validates the scene and
resolution in each 3DMark archive, and checks both X-Ray command lines and
`jit=nil` before using a CoP result. For SFIV, check `actual.png` for the
game's final AVERAGE. The positive-interval frame sample includes UI time.
`WINEMSYNC=1` records a request. Only a corresponding Wine startup message
confirms activation. The other scenes request both ESYNC and MSYNC off.

## Sikarugir pre-built Wine for x86_64 hosts

Run once per machine:

```sh
scripts/run_python.sh scripts/wine/install_wine.py \
  --engine sikarugir-cx-24.0.7 \
  --target-id sikarugir-cx-24.0.7 \
  --register-in-manifest
```

The script:
1. Fetches `WS12WineCX24.0.7_<rev>.tar.xz` from [`Sikarugir-App/Engines`](https://github.com/Sikarugir-App/Engines) and extracts `wswine.bundle/` into `experiments/wine/<id>/`.
2. Fetches the matching `Template-*.tar.xz` from [`Sikarugir-App/Wrapper`](https://github.com/Sikarugir-App/Wrapper) and drops its `Frameworks/*.dylib` files plus their version-alias symlinks (FreeType, libinotify, etc.) and `.framework` bundles (GStreamer.framework, SikarugirSdk.framework) into `experiments/wine/vendor/`. A single shared `vendor/` is reused by every installed wine engine on this machine.
3. Renames `bin/wine` → `bin/wine.real` and `bin/wineserver` → `bin/wineserver.real`, then writes thin Bash shims that export `DYLD_FALLBACK_LIBRARY_PATH` and `DYLD_FALLBACK_FRAMEWORK_PATH` pointing at `vendor/` so Wine's `dlopen()` calls (FreeType etc.) find the co-located dylibs and framework bundles.
4. Audits the bundle's `winemac.so` for the `_macdrv_functions` symbol (refuses to register a stripped build).
5. Appends a `[[wine]]` entry to `manifest.toml` with
   `metal_surface_protocol="legacy-macdrv-symbols:<target-id>"` and its archival patch
   metadata.

## Directory layout

```
experiments/wine/
├── manifest.toml         (committed; Wine root registry)
├── README.md             (committed; this file)
├── vendor/               (gitignored; shared dylib + framework dir)
│   ├── libfreetype.6.dylib
│   ├── libfreetype.dylib -> libfreetype.6.dylib
│   ├── GStreamer.framework/
│   ├── SikarugirSdk.framework/
│   └── …  (≈94 dylibs + 55 version-alias symlinks)
└── <target-id>/          (gitignored; wswine.bundle contents)
    ├── bin/wine          (shim — exports DYLD_FALLBACK_*_PATH=…vendor/)
    ├── bin/wine.real     (CrossOver Perl wrapper, unused)
    ├── bin/wineserver    (shim)
    └── lib/wine/…
```

After install, the resolver picks it up automatically:

```sh
scripts/run_python.sh scripts/wine/resolve.py --list   # should show OK sikarugir-cx-24.0.7
```

For a CX comparison, select `--wine-id sikarugir-cx-24.0.7` in the single-experiment runner and use matching x86_64 builds.

## Which Wine roots work today

The legacy audit ran on Apple Silicon in May 2026. Hadron was checked in December 2026.

| Source | Works? | How to qualify |
|---|---|---|
| **Hadron 0.4.1** | x86 guest | ARM64 Wine with FEX and the legacy macdrv bridge. Verified with x86 display-mode and command-stream probes. |
| **`Sikarugir-App/Engines` pre-built** (`WS12WineCX24.0.7_*`, `WS12WineSikarugir10.0_*`) | ✅ | `install_wine.py` — fully automated. |
| **Self-built Wine** with `wine/patches/winemac-expose-symbols-<ver>.patch` applied | ✅ | Follow 3Shain's [DXMT Installation Guide for Geeks](https://github.com/3Shain/dxmt/wiki/DXMT-Installation-Guide-for-Geeks); also documented in `wine/patches/README.md`. |
| **[`3Shain/wine`](https://github.com/3Shain/wine) fork release `v9.9-mingw`** (the upstream-DXMT author's Wine, `wine-9.9-4-g496a727`) | ✅ | Manual: extract the release `wine.tar.gz` into `experiments/wine/3shain-v9.9/` and add the `manifest.toml` entry (`metal_surface_protocol = "legacy-macdrv-symbols:3shain-v9.9"`). Bootstrap any fresh/version-updated prefix once with `WINEDLLOVERRIDES="mscoree=;mshtml="` — the tarball bundles no Wine Mono/Gecko and the mono-install dialog hangs headless runs. Verified 2026-08-26: triangle x64+x86/wow64 and SFIV end-to-end; see R-WMB-6.2. |
| CodeWeavers CrossOver product (`~/Applications/CrossOver.app`) | ❌ blocked | Four issues audited on CrossOver 26 (2026-05-11): (1) `bin/wine` Perl wrapper demands a bottle — bypassable via `wineloader` or `cxbottle --create` + `wine --bottle <name>`; (2) wow64 missing `MemoryWineLoadUnixLibByName` (class 1002), **not bypassed by bottle context**; (3) `ntdll.so` hardcodes `/opt/cxoffice/lib/wine`, `WINEDLLDIR0`/`WINEDLLPATH` don't take effect; (4) `CrossOver.app/lib/wine/` is SIP/codesign-protected — `winemetal.so` cannot be staged. No dxmt9-side fix unblocks all four. Use Sikarugir-Engines. |
| Heroic `Wine-11.x`, `Wine-11.x-DXMT`, `Wine-Crossover-23.7.1-1` | ❌ | None. `winemac.so` is stripped. The `-DXMT` suffix bundles dxmt's pre-built D3D11 DLLs only; it does **not** patch `winemac.so` (md5-identical to vanilla). |

## Binary paths must be POSIX, not `D:\`

Sikarugir's (and any other macOS) Wine re-runs `wineboot` at every `wine` invocation when it detects a stale `.update-timestamp` or new macOS mount, and that wineboot rewrites `dosdevices/<letter>:` to whatever mount it auto-claims (in practice `D:` ends up pointing at a cryptex mount on this machine). dxmt9 therefore uses the **local POSIX path** to the binary inside `experiments/apps_3rd/<name>/`; Wine resolves that through its built-in `Z:` drive (= `/`). The `install_drive_letter` field in CATALOGUE stays for documentation but no longer routes the launch path.

## Manually-placed bundles

Drop a Heroic-style bundle (the `Contents/Resources/wine/` layout) into this
directory; it is gitignored. Reference it in `manifest.toml` with `source =
"manual"`, a `$REPO_ROOT/experiments/wine/...` path, and an exact
`metal_surface_protocol`. A new Wine build remains `unknown` until its WSI
protocol is qualified; symbol visibility alone does not qualify the legacy
path.

## What is and isn't committed

- Committed: `manifest.toml`, this README.
- Gitignored: every other file under `experiments/wine/` — bundle directories, the runtime dylibs `install_wine.py` deposits here, shim wrappers, downloaded tarballs.
