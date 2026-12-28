# Building dxmt9 from Source

Developer guide: toolchain setup, the two build lanes, runtime layout,
manual installation, and formal verification. For a prebuilt package,
see the installation section of the top-level [README](../README.md).

## Prerequisites

**Apple Silicon Mac with macOS 26 (Tahoe) or newer and Xcode Command Line Tools**
(Metal 4 SDK headers required):

```sh
xcode-select --install
```

**Homebrew packages** (see `Brewfile`):

```sh
brew bundle
```

This installs system and bootstrap tools:

| Package | Purpose |
|---|---|
| `meson` + `ninja` | Build system |
| `ripgrep` | Fast repository/script helper searches |
| `mise` | Optional manager for the pinned uv version and project tasks/environment |
| `llvm` | C++23 / ObjC++ compiler and `clang-tidy` |
| `clang-format` | Source formatter |
| `temurin`, `tla+-toolbox` (casks) | Java runtime and TLC model checker for formal verification |
| `msitools`, `winetricks` | Optional Wine experiment helpers |
| `ghidra` | Native target application analysis through REA; see [REA setup](../agents/rules/debug_rea.rules.md) |

**Python via uv, optionally launched by mise** (see `.mise.toml`,
`.python-version`, `pyproject.toml`, and the committed `uv.lock`):

```sh
mise trust
mise install
mise run python:check
```

mise pins uv and provides the convenience tasks above, but it does not own
Python. uv reads the exact request from `.python-version`, accepts only an
uv-managed interpreter, and installs the committed lockfile resolution. If
mise is unavailable, install a compatible uv on `PATH` and use:

```sh
uv sync --locked --managed-python
scripts/run_python.sh scripts/check/audit_python_environment.py
```

There is no activation step and no environment path is added to `PATH`. Run
repository Python commands through `scripts/run_python.sh`; it prefers the
mise-pinned uv when available and otherwise invokes the PATH uv. Meson and
repository shell entry points use the same launcher and therefore never select
a system, Homebrew, Conda, or agent-specific Python. The launcher creates or
synchronizes the environment on demand.

**llvm-mingw** (required for the Win32 PE bridge DLLs):

`llvm-mingw` is not in Homebrew. Download the latest pre-built universal binary from GitHub and unpack it:

```sh
curl -L https://github.com/mstorsjo/llvm-mingw/releases/download/20260324/llvm-mingw-20260324-ucrt-macos-universal.tar.xz \
  | tar -xJ --strip-components=1 -C ~/llvm-mingw
```

Then add it to your PATH for the cross-compilation step:

```sh
export PATH="$HOME/llvm-mingw/bin:$PATH"
```

## Build

dxmt9 supports two deployment lanes:

| Lane | Use case | PE DLLs | Unix provider |
|---|---|---|---|
| Wine runtime builtin | DXMT-style runtime integration | Wine-builtin `d3d9.dll` + `winemetal_dxmt9.dll` | runtime-installed `winemetal_dxmt9.so` |
| Native app-local | DXVK-style per-application package | native PE `d3d9.dll` + `winemetal_dxmt9.dll` beside the game | app-local `winemetal_dxmt9.so` |

Both lanes intentionally keep `winemetal_dxmt9.so` as a separate Wine unixlib
provider. A `d3d9.dll`-only app-local package is not a supported artifact.

Set common paths first:

```sh
export PATH="$HOME/llvm-mingw/bin:$PATH"
export WINE_ROOT="/path/to/wine/runtime"
```

`WINE_ROOT` is the root that contains `bin/wine` or `bin/wine64` and
`lib/wine/`.

### Host Unit Build

```sh
meson setup build
meson compile -C build
meson test -C build
```

Output:

- `build/src/winemetal/unix/winemetal_dxmt9.so`

To use the Homebrew LLVM toolchain explicitly:

```sh
CC=$(brew --prefix llvm)/bin/clang \
CXX=$(brew --prefix llvm)/bin/clang++ \
meson setup build
```

### Native concurrency checks

Supported Clang builds enable `-Wthread-safety`, `-Wthread-safety-beta` for
lock order, and `-Wfunction-effects`.
Use `DXMT9_GUARDED_BY` for protected data, `DXMT9_REQUIRES` for callers that
must hold a lock, and `DXMT9_NONBLOCKING` for bounded work such as ring
cursor checks. A condition-variable wait can use `dxmt9::ScopedUniqueLock`
and pass `lock.native()` to the wait. Use `DXMT9_ACQUIRED_AFTER` to document
nested acquisition order. The `dxmt9-clang-contracts` Meson test compiles
valid and deliberately invalid examples with the host target flags.

After building both host and PE targets, run
`scripts/run_python.sh scripts/check/run_clang_tidy_diff.py --use-after-move`
to check working-tree edits. CI passes `--base` for committed changes and
`--pe-build build-win32-x64` for its app-local PE build. Ninja dependencies
select translation units for edited headers. Missing runtime coverage or a
move diagnostic on a changed file fails the check.

Install the pinned Lean toolchain with elan for the test oracles. The runner
builds them with Lake and keeps the instrumented host build in
`build-tsan-ubsan/`. Never stage its binaries into Wine.

```sh
bash scripts/run_suites/run_tsan_ubsan.sh --quick
bash scripts/run_suites/run_tsan_ubsan.sh --cpu-only
bash scripts/run_suites/run_tsan_ubsan.sh
```

The default runs native CPU suites and two Metal GPU oracles. CI uses
`--cpu-only`, which includes Metal queue and concurrency tests. TSan and
UBSan stop the failing test at the first diagnostic. Use `--gpu` to rerun
the GPU oracles separately.

### Shared Unix Providers (`x86_64` and `arm64`)

On Apple Silicon, Rosetta Wine hosts run Wine64 as `x86_64`, while native ARM64
Wine hosts (Wine 11.23+ ARM64 / ARM64EC builds) run Wine natively as `arm64`
(`aarch64-unix`). Build the `x86_64` unix provider against the target Wine
runtime:

```sh
meson setup build-x86_64-builtin \
  --native-file cross/x86_64-macos.ini \
  -Dwine_install_path="$WINE_ROOT"
meson compile -C build-x86_64-builtin
```

And build the `arm64` unix provider using either an ARM64 Wine runtime
(`-Dwine_install_path=...`) or the bundled `@rpath/` TAPI stubs
(`-Dwine_unix_link_stubs=true`):

```sh
meson setup build-arm64-builtin \
  --native-file cross/arm64-macos.ini \
  -Dbuild_tests=false \
  -Dwine_unix_link_stubs=true
meson compile -C build-arm64-builtin
```

Note: keep `~/llvm-mingw/bin` off `PATH` when configuring or compiling Darwin
unix builds (`build`, `build-x86_64-builtin`, `build-arm64-builtin`).

Outputs:

- `build-x86_64-builtin/src/winemetal/unix/winemetal_dxmt9.so`
- `build-arm64-builtin/src/winemetal/unix/winemetal_dxmt9.so`

The link against the Wine runtime matters: `winemetal_dxmt9.so` must carry
`@rpath/winemac.so` / `@rpath/ntdll.so` install-name dependencies for
Wine's unixlib lookup to accept it. The canonical build target runs an
install-name fixup post-link; a direct
`ninja src/winemetal/unix/winemetal_dxmt9.so` skips it. The audit
`scripts/check/audit_winemetal_install_names.py` (meson test
`dxmt9-winemetal-install-name-audit`) checks for this regression.

### Lane 1: Wine Runtime Builtin

With a local Wine toolchain/runtime root (providing `winebuild`,
`libwinecrt0.a`, `libntdll.a`, `libdbghelp.a`, `winemac.so`, and `ntdll.so`),
pass `-Dwine_install_path="$WINE_ROOT"` (or `-Dwine_build_path=...`). For
standalone builtin PE DLLs without a local Wine tree (used by CI and
`./install.sh --crossover` overlays), omit both options — Meson defines
`-DDXMT9_WINE_BUILTIN_DLL=1` and stamps the 32-byte `"Wine builtin DLL"`
header via `scripts/tools/stamp_wine_builtin.py`.

Build the 64-bit PE DLLs:

```sh
meson setup build-win32-x64-builtin \
  --cross-file cross/x86_64-windows.ini \
  -Dwine_builtin_dll=true \
  -Dwine_install_path="$WINE_ROOT"
meson compile -C build-win32-x64-builtin
```

Build the 32-bit WoW64 PE DLLs:

```sh
meson setup build-win32-x86-builtin \
  --cross-file cross/i686-windows.ini \
  -Dwine_builtin_dll=true \
  -Dwine_install_path="$WINE_ROOT"
meson compile -C build-win32-x86-builtin
```

Build the standalone ARM64X hybrid builtin PE DLLs (omit `-Db_lto=true` for
`arm64ec`/`arm64`):

```sh
meson setup build-win32-arm64ec-builtin \
  --cross-file cross/arm64ec-windows.ini \
  -Dwine_builtin_dll=true
meson compile -C build-win32-arm64ec-builtin

meson setup build-win32-arm64-builtin \
  --cross-file cross/aarch64-windows.ini \
  -Dwine_builtin_dll=true
meson compile -C build-win32-arm64-builtin

scripts/run_python.sh scripts/tools/link_arm64x.py \
  --builtin \
  --arm64ec-build-dir build-win32-arm64ec-builtin \
  --arm64-build-dir build-win32-arm64-builtin \
  --output-dir build-win32-arm64x-builtin
```

Outputs:

| Arch | D3D9 DLL | Bridge DLL | D3D8.1 Shim (x86 only) |
|---|---|---|---|
| x64 | `build-win32-x64-builtin/src/win32/d3d9.dll` | `build-win32-x64-builtin/src/winemetal/winemetal_dxmt9.dll` | — |
| x86 | `build-win32-x86-builtin/src/win32/d3d9.dll` | `build-win32-x86-builtin/src/winemetal/winemetal_dxmt9.dll` | `build-win32-x86-builtin/src/d3d8/d3d8.dll` |
| arm64x | `build-win32-arm64x-builtin/src/win32/d3d9.dll` | `build-win32-arm64x-builtin/src/winemetal/winemetal_dxmt9.dll` | — |

### Lane 2: Native App-Local

The app-local lane disables builtin post-processing. Native `d3d9.dll` does not
statically import `winemetal_dxmt9.dll`; it loads the sibling bridge DLL from the
application directory at runtime.

Build the 64-bit app-local PE DLLs:

```sh
meson setup build-win32-x64 \
  --cross-file cross/x86_64-windows.ini \
  -Dwine_builtin_dll=false
meson compile -C build-win32-x64
```

Build the 32-bit app-local PE DLLs:

```sh
meson setup build-win32-x86 \
  --cross-file cross/i686-windows.ini \
  -Dwine_builtin_dll=false
meson compile -C build-win32-x86
```

Build the ARM64EC, native ARM64, and linked ARM64X hybrid PE DLLs (for native
ARM64 Wine):

```sh
meson setup build-win32-arm64ec \
  --cross-file cross/arm64ec-windows.ini \
  -Dwine_builtin_dll=false
meson compile -C build-win32-arm64ec

meson setup build-win32-arm64 \
  --cross-file cross/aarch64-windows.ini \
  -Dwine_builtin_dll=false
meson compile -C build-win32-arm64

scripts/run_python.sh scripts/tools/link_arm64x.py
```

Create a full multi-arch app-local package (including Universal `winemetal_dxmt9.so`,
`pe/arm64ec`, and `pe/arm64x`):

```sh
scripts/run_python.sh scripts/tools/package_app_local.py \
  --clean \
  --arch all \
  --include-crossover-builtin \
  --require-d3d8 \
  --aarch64-builtin-pe-build-dir build-win32-arm64x-builtin/src \
  --arm64-unix-build-dir build-arm64-builtin/src \
  --arm64ec-pe-build-dir build-win32-arm64ec/src \
  --arm64x-pe-build-dir build-win32-arm64x/src \
  --universal-unix \
  --output-dir dist/dxmt9-app-local
```

Package outputs:

```text
dist/dxmt9-app-local/
  dxmt9-deploy.json
  dxmt9.conf
  README.txt
  install.sh
  builtin/x86_64-windows/{d3d9.dll,winemetal_dxmt9.dll}
  builtin/i386-windows/{d3d8.dll,d3d9.dll,winemetal_dxmt9.dll}
  builtin/aarch64-windows/{d3d9.dll,winemetal_dxmt9.dll}
  pe/x64/{d3d9.dll,winemetal_dxmt9.dll,libc++.dll,libunwind.dll}
  pe/x86/{d3d8.dll,d3d9.dll,winemetal_dxmt9.dll,libc++.dll,libunwind.dll}
  pe/arm64ec/{d3d9.dll,winemetal_dxmt9.dll,libc++.dll,libunwind.dll}
  pe/arm64x/{d3d9.dll,winemetal_dxmt9.dll}
  unix/x86_64-unix/winemetal_dxmt9.so
  unix/aarch64-unix/winemetal_dxmt9.so
  unix/universal/winemetal_dxmt9.so
```

This is the same package the release workflow
(`.github/workflows/release.yml`) publishes on version tags.

## Runtime Layout

`dxmt9` is split into three runtime binaries:

| Binary | Kind | Role |
|---|---|---|
| `d3d8.dll` | PE DLL (optional, x86 only) | Native 32-bit D3D8.1 compatibility shim; lazily delegates to in-process `d3d9.dll` (zero `winemetal`/Metal imports) |
| `d3d9.dll` | PE DLL | User-facing D3D9 entry points loaded by the app |
| `winemetal_dxmt9.dll` | PE DLL | PE bridge that dispatches `dxmt9c_*` and shader/provider calls into `winemetal_dxmt9.so` |
| `winemetal_dxmt9.so` | Wine unixlib provider | Single unix-side root for generated dispatch, provider/runtime code, and shader-service handlers |

The two lanes differ only in how those binaries are discovered:

- Builtin: Wine loads builtin `d3d9.dll`; `d3d9.dll` imports builtin
  `winemetal_dxmt9.dll`; `winemetal_dxmt9.dll` uses Wine builtin unixlib metadata to find
  runtime-installed `winemetal_dxmt9.so`.
- App-local: Wine's normal DLL search loads `d3d9.dll` next to the game;
  `d3d9.dll` dynamically loads sibling `winemetal_dxmt9.dll`; `winemetal_dxmt9.dll` locates
  `winemetal_dxmt9.so` from `DXMT9_WINEMETAL_SO`, its own directory, or the process
  executable directory. Runtime provider fallback is disabled unless
  `DXMT9_ALLOW_RUNTIME_PROVIDER_FALLBACK=1` is set.

The PE bridge must not import a Mach-O `.dylib` or `.so` directly.

## Installing a Local Build

Choose one lane per prefix/application. Do not mix builtin and app-local
installations for the same game while debugging load-order issues.

You also need a recent macOS Wine build with:

- unixlib support, including `MemoryWineLoadUnixLibByName` for app-local mode;
- `winemac.drv`;
- a standard Wine runtime layout with `x86_64-windows`, `i386-windows`, and
  `x86_64-unix` when running both x64 and x86 games.

See the top-level README for which Wine runtimes are known to work with
real games (the `winemac.so` symbol-export requirement).

Typical `WINE_ROOT` examples:

- GPTK:
  `/Applications/Game Porting Toolkit.app/Contents/Resources/wine`
- CrossOver:
  `/Applications/CrossOver.app/Contents/SharedSupport/CrossOver`
- Vanilla Wine:
  the root that contains `bin/wine64` and `lib/wine/`

Typical `WINEPREFIX` examples:

- GPTK or vanilla Wine:
  `~/.wine` or a custom prefix path
- CrossOver:
  the bottle prefix path managed by CrossOver

Known unsupported host:

- GPTK 1.1 / Wine 7.7, which is too old for this unixlib bridge model

### Install Lane 1: Wine Runtime Builtin

For a compatible `WINE_ROOT` with writable `lib/wine/` (such as Hadron,
Sikarugir, or self-built Wine with the macdrv symbol-export patch — note that
stripped Heroic / Gcenx builds work via the app-local `winehq-owned-layer`
fallback without patching `lib/wine/`, per
[README.md](../README.md#requirements)), use the installer helper:

```sh
bash scripts/install/install_heroic_wine.sh \
  --prefix "$WINEPREFIX" \
  --wine-root "$WINE_ROOT"
```

The script installs x64 artifacts by default and automatically installs the
WoW64 x86 lane (including `d3d8.dll` when present) when
`build-win32-x86-builtin` exists. It creates one-time `.dxmt9-backup` copies
before overwriting existing files.

Manual install layout:

| Arch | Source | Destination |
|---|---|---|
| x64 | `build-win32-x64-builtin/src/win32/d3d9.dll` | `$WINE_ROOT/lib/wine/x86_64-windows/d3d9.dll` |
| x64 | `build-win32-x64-builtin/src/winemetal/winemetal_dxmt9.dll` | `$WINE_ROOT/lib/wine/x86_64-windows/winemetal_dxmt9.dll` |
| x64 | `~/llvm-mingw/x86_64-w64-mingw32/bin/libc++.dll` | `$WINEPREFIX/drive_c/windows/system32/libc++.dll` |
| x64 | `~/llvm-mingw/x86_64-w64-mingw32/bin/libunwind.dll` | `$WINEPREFIX/drive_c/windows/system32/libunwind.dll` |
| x86 | `build-win32-x86-builtin/src/d3d8/d3d8.dll` | `$WINE_ROOT/lib/wine/i386-windows/d3d8.dll` |
| x86 | `build-win32-x86-builtin/src/win32/d3d9.dll` | `$WINE_ROOT/lib/wine/i386-windows/d3d9.dll` |
| x86 | `build-win32-x86-builtin/src/winemetal/winemetal_dxmt9.dll` | `$WINE_ROOT/lib/wine/i386-windows/winemetal_dxmt9.dll` |
| x86 | `~/llvm-mingw/i686-w64-mingw32/bin/libc++.dll` | `$WINEPREFIX/drive_c/windows/syswow64/libc++.dll` |
| x86 | `~/llvm-mingw/i686-w64-mingw32/bin/libunwind.dll` | `$WINEPREFIX/drive_c/windows/syswow64/libunwind.dll` |
| host | `build-x86_64-builtin/src/winemetal/unix/winemetal_dxmt9.so` | `$WINE_ROOT/lib/wine/x86_64-unix/winemetal_dxmt9.so` |

The helper also mirrors the PE DLLs into prefix `system32` and `syswow64`
because some launcher workflows inspect prefix DLLs before applying builtin
overrides.

Run with builtin override (omit `d3d8` if not using the D3D8.1 shim):

```sh
WINEPREFIX="$WINEPREFIX" \
WINEDLLOVERRIDES="d3d8,d3d9=b" \
"$WINE_ROOT/bin/wine" game.exe
```

Running 32-bit D3D8/D3D9 games requires a WoW64-enabled Wine runtime and prefix.

### Install Lane 2: Native App-Local

Copy one PE architecture plus the host unix provider into the game executable
directory.

For a 64-bit game:

```sh
GAME_DIR="/path/to/game"
cp dist/dxmt9-app-local/pe/x64/d3d9.dll "$GAME_DIR/"
cp dist/dxmt9-app-local/pe/x64/winemetal_dxmt9.dll "$GAME_DIR/"
cp dist/dxmt9-app-local/pe/x64/libc++.dll "$GAME_DIR/"
cp dist/dxmt9-app-local/pe/x64/libunwind.dll "$GAME_DIR/"
cp dist/dxmt9-app-local/unix/x86_64-unix/winemetal_dxmt9.so "$GAME_DIR/"
```

For a 32-bit game (omit `d3d8.dll` for D3D9-only games):

```sh
GAME_DIR="/path/to/game"
cp dist/dxmt9-app-local/pe/x86/d3d8.dll "$GAME_DIR/"
cp dist/dxmt9-app-local/pe/x86/d3d9.dll "$GAME_DIR/"
cp dist/dxmt9-app-local/pe/x86/winemetal_dxmt9.dll "$GAME_DIR/"
cp dist/dxmt9-app-local/pe/x86/libc++.dll "$GAME_DIR/"
cp dist/dxmt9-app-local/pe/x86/libunwind.dll "$GAME_DIR/"
cp dist/dxmt9-app-local/unix/x86_64-unix/winemetal_dxmt9.so "$GAME_DIR/"
```

Run without forcing Wine's builtin D3D9:

```sh
WINEPREFIX="$WINEPREFIX" \
"$WINE_ROOT/bin/wine" "$GAME_DIR/game.exe"
```

If the launcher needs an explicit override, use native-first:

```sh
WINEDLLOVERRIDES="d3d8,d3d9=n,b"
```

Do not use `WINEDLLOVERRIDES="d3d8=b"` or `WINEDLLOVERRIDES="d3d9=b"` for
app-local mode; it bypasses the DLLs next to the game.

## Verify TLA+ Specs

The concurrency-sensitive subsystems are formally verified with TLC under
`specs/verification/tla/` (see
[specs/verification/spec.md](../specs/verification/spec.md) for the active
inventory):

```sh
TLA2TOOLS_JAR="/Applications/TLA+ Toolbox.app/Contents/Eclipse/tla2tools.jar" \
  bash scripts/check/verify_tla.sh
```

Expected output: `Model checking completed. No error has been found.` for
every module. The same check runs as part of `meson test`. Without
`TLA2TOOLS_JAR` (or `tlc` on PATH), the script downloads `tla2tools.jar`
itself and only needs a Java runtime.

## Repository Layout

```
include/dxmt9/   Public headers (core.hpp, assert.hpp, winemetal.h, device_c.h)
src/             Implementation (D3D9 frontend, Metal runtime, util, bridge layers)
  win32/         Win32 PE forwarding layer (`d3d9.dll`)
  winemetal/     Unified bridge stack (`winemetal_dxmt9.dll` + `winemetal_dxmt9.so`)
cross/           Meson cross/native files for macOS unix and Windows PE builds
tests/           Regression and conformance suites
  native/        Fast native unit/spec tests by owner (core, shader, backend,
                 bridge, smoke)
  shader_runner/ shader_runner_dxmt9 plus manifest-driven .shader_test corpus
  conformance/   Wine-oracle PE D3D9 conformance tests
  integration/   Wine/WSI end-to-end smoke tests
  fixtures/      Static test fixtures
specs/           Specifications and formal verification
  architecture/  Project-wide architecture, DOD, and provenance contracts
  backend/       Metal 4 translation, DirectWireEncode, pass lowering, and lifetime
  configuration/ Runtime configuration file, precedence, and log/cache specs
  d3d9/          D3D9 COM, caps, formats, shader IR/AIR, and WSI contracts
  deploy/        Wine runtime and native app-local deployment specs
  verification/  TLA+ specs (command queue, resource lifetime, present pacing,
                 wire protocol, Metal 4 sync, ...) + .cfg model files
  gap.md         Spec–implementation gap tracker
scripts/         Purpose-organized helper scripts; see scripts/README.md
                 (codegen, check, build_apps, run_apps, run_suites, install,
                 tools)
```

## Optional native Perfetto tracing

`-Ddxmt9_perfetto=true` enables the pinned in-process Perfetto SDK in the unix
provider. The default is `false`; PE builds reject enabling this option. Build
both PE architectures after any bridge schema change, even though neither PE
binary links Perfetto.

```sh
meson configure build -Ddxmt9_perfetto=true
meson compile -C build
meson configure build-x86_64-builtin -Ddxmt9_perfetto=true
meson compile -C build-x86_64-builtin
meson compile -C build-win32-x64-builtin
meson compile -C build-win32-x86-builtin
```

An enabled build remains idle without a validated `DXMT9_TRACE_CONFIG` request.
Use the catalogue runner to create requests and check receipts; a trace viewer
opening a file does not qualify it. See [CPU tracing](../agents/skills/cputrace/SKILL.md) and [GPU tracing](../agents/skills/gputrace/SKILL.md)
and the [requirement evidence matrix](../specs/tracing/gap.md#requirement-evidence-matrix).
