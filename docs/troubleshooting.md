# Troubleshooting dxmt9

Common setup, compatibility, shader-cache, and log-collection checks for
running Direct3D 9 and 32-bit Direct3D 8.1 (`d3d8.dll`) games with `dxmt9`.

## 1. Confirm `dxmt9` Actually Loaded (vs. WineD3D Fallback)

If performance or rendering looks identical to WineD3D, check whether Wine
loaded `dxmt9`:

```sh
MTL_HUD_ENABLED=1 DXMT9_LOG_LEVEL=Info DXMT9_LOG_PATH=/tmp/dxmt9.log wine Game.exe
```

- With `MTL_HUD_ENABLED=1`, Metal's overlay appears in the top corner (if no
  Metal HUD appears, the game fell back to WineD3D/OpenGL).
- Check `/tmp/dxmt9.log` (or `stderr`) for `dxmt9` startup messages.

## 2. macOS Gatekeeper / Quarantine Blocks Downloaded Binaries

Archives downloaded from a browser may carry `com.apple.quarantine`, causing
macOS to block loading `winemetal_dxmt9.so` or DLLs. Clear quarantine on the
unpacked directory or game folder:

```sh
xattr -dr com.apple.quarantine /path/to/dxmt9-or-game-dir
```

## 3. Game Falls Back to WineD3D or Ignores App-Local DLLs

1. **Wrong DLL override:** Do **not** set `WINEDLLOVERRIDES="d3d9=b"` for
   app-local installs — it bypasses the `d3d9.dll` next to the game. Use
   native-first instead:
   ```sh
   WINEDLLOVERRIDES="d3d9=n,b"
   ```
2. **Wrong PE architecture (`x64` vs `x86`):** Check whether the game executable
   is 32-bit or 64-bit:
   ```sh
   file /path/to/Game.exe
   ```
   - `PE32+ executable ... x86-64` → copy files from `pe/x64/`
   - `PE32 executable ... Intel 80386` → copy files from `pe/x86/`
3. **Missing sibling files:** Ensure `d3d9.dll`, `winemetal_dxmt9.dll`,
   `libc++.dll`, `libunwind.dll`, and `winemetal_dxmt9.so` are all in the **same
   directory as the game executable** (not just a parent launcher folder if the
   actual game binary lives in `Bin/` or `Win64/`).

## 4. App-Local Fails on Sikarugir or `3Shain/wine v9.9`

Wine 9-based builds (such as `sikarugir-cx-24.0.7` and `3Shain/wine v9.9-mingw`)
do not implement `MemoryWineLoadUnixLibByName`, so app-local `winemetal_dxmt9.so`
loading returns `STATUS_INVALID_INFO_CLASS`.

Use the **Wine runtime builtin lane** described in
[docs/build.md](build.md#install-lane-1-wine-runtime-builtin) instead.

## 5. Black Window or `CreateDevice` Fails (Surface Attachment / Stripped `winemac.so`)

`dxmt9` prefers `ExtEscape`, `_macdrv_functions`, or flat `macdrv` exports when
a Wine build provides them, and automatically falls back to its zero-config
`winehq-owned-layer` AppKit/Objective-C `WineWindow` path on stripped upstream
WineHQ / Heroic / Gcenx builds (disable only for diagnostics with
`DXMT9_DISABLE_OWNED_LAYER_FALLBACK=1`).

- On **CrossOver (stable / 26.x)**, `ntdll.so` rejects app-local
  `MemoryWineLoadUnixLibByName`; use `./install.sh --crossover "<BottleName>"`
  instead of dropping DLLs into the game folder.
- If a window stays black or `CreateDevice` fails, collect a log with
  `DXMT9_LOG_LEVEL=Info` and verify the reported `layer_acquisition` path and
  that you are on a supported runtime listed in
  [README.md](../README.md#requirements) (note: GPTK 1.1 / Wine 7.7 is
  unsupported).

## 6. Unsupported macOS Version or Hardware (Metal 4 Required)

`dxmt9` requires **Apple Silicon** and **macOS 26 (Tahoe) or newer**
(`MTLGPUFamilyMetal4`). Intel Macs and macOS 15 or older are unsupported and
fail device initialization.

## 7. 32-Bit (WoW64) Games Fail to Launch

- Use `pe/x86/` DLLs (`d3d9.dll`, `winemetal_dxmt9.dll`, `libc++.dll`,
  `libunwind.dll`) paired with the host unixlib matching your Wine runtime:
  - Native ARM64 Wine (CrossOver Preview ARM64, Hadron):
    `unix/aarch64-unix/winemetal_dxmt9.so`
  - x86_64 Wine under Rosetta 2 (Sikarugir, `3Shain/wine v9.9`):
    `unix/x86_64-unix/winemetal_dxmt9.so`
- Ensure your Wine runtime has WoW64 enabled.

## 8. Shader Stutter, Corrupt Rendering, or Post-Upgrade Glitches

`dxmt9` caches compiled Metal pipelines in an `MTL4Archive` under:

- `$DXMT9_CACHE_DIR` (if set), otherwise
- `$XDG_CACHE_HOME/dxmt9`, otherwise
- `$HOME/Library/Caches/dxmt9`

After upgrading `dxmt9` or macOS, or when diagnosing shader glitches, delete only
the `dxmt9` shader archive files:

```sh
rm -f "$HOME/Library/Caches/dxmt9"/dxmt9-shaders-v*.metallib-archive*
```

If startup prewarming causes stutter or memory pressure, test lazy or disabled
prewarm:

```sh
DXMT9_PREWARM=lazy
# or
DXMT9_PREWARM=disabled
```

## 9. Fresh `3Shain/wine` Prefix Hangs on Mono/Gecko Prompts

`3Shain/wine v9.9-mingw` does not bundle Wine Mono or Gecko. Bootstrap a fresh
prefix once with:

```sh
WINEDLLOVERRIDES="mscoree=;mshtml=" wineboot -u
```

## 10. Native ARM64 Wine & FEX Troubleshooting (CrossOver Preview, Hadron, ARM64EC/WoW64)

Native ARM64 Wine runtimes run x86/x64 Windows game code through FEX
(`libwow64fex.dll` / `libarm64ecfex.dll`) while executing `winemetal_dxmt9.so`
natively as `arm64`. Most ARM64-specific issues come from architecture pairing,
FEX JIT/x87 settings, or WoW64/FEX exceptions rather than Metal rendering.

### 10.1 PE and Unix Architecture Pairing

Always match the unixlib to the **Wine host** architecture and the PE DLLs to
the **game** (and Wine ABI):

- **32-bit (WoW64) game on ARM64 Wine**: `pe/x86/` +
  `unix/aarch64-unix/winemetal_dxmt9.so`
- **64-bit game on ARM64 Wine**: `pe/arm64x/` or `pe/arm64ec/`
  (`./install.sh "/path/to/game" --wine-arch arm64`) +
  `unix/aarch64-unix/winemetal_dxmt9.so`
- Never stage `unix/x86_64-unix/winemetal_dxmt9.so` or `pe/x64/` onto a native
  ARM64 Wine host.

### 10.2 CPU Bottlenecks, x87 Overhead, and Audio Crackling

Software 80-bit x87 emulation and cold JIT translation can cause heavy CPU
stalls and audio stuttering under FEX WoW64:

```sh
FEX_X87REDUCEDPRECISION=1 \
FEX_DISKCACHE=1 \
FEX_DISKCACHEMAXFILESIZE=4294967296 \
FEX_DYNAMICL1CACHE=0 \
wine Game.exe
```

- **`FEX_X87REDUCEDPRECISION=1`**: Eliminates most software 80-bit x87 overhead
  and audio crackling. If an older title exhibits physics, animation, or math
  glitches, retry with `FEX_X87REDUCEDPRECISION=0`.
- **`FEX_DISKCACHE=1` / `FEX_DISKCACHEMAXFILESIZE=4294967296`**: Persists
  translated blocks across launches (up to 4 GiB). After upgrading Wine or FEX,
  clear FEX's disk cache or test with `FEX_DISKCACHE=0` if you hit stale-code
  crashes.
- **`FEX_DYNAMICL1CACHE=0`**: Keeps a fixed L1 code cache size; useful if
  dynamic L1 cache resizing causes frame-time spikes or stutter.

### 10.3 Self-Modifying Code (SMC) / DRM Crashes vs. Loading-Screen Livelocks

Packed, obfuscated, or DRM-protected titles may crash immediately under
default SMC checks. Try tightening SMC validation only for affected titles:

```sh
FEX_SMCCHECKS=mtrack
# or (heavier; see warning below)
FEX_SMCCHECKS=full
```

> **Warning:** `FEX_SMCCHECKS=full` can trigger loading-screen livelocks inside
> FEX's `_sigtramp` / `NtProtectVirtualMemory` path (observed in
> *S.T.A.L.K.E.R.: Call of Pripyat* on CrossOver Preview 20261223). Prefer the
> default setting or `mtrack` unless a specific title requires `full`.

### 10.4 Memory Ordering & Sync Primitives

- Keep hardware TSO enabled (`FEX_TSOENABLED=1`) when diagnosing multithreaded
  crashes, hangs, or corrupted state.
- If a game stalls or stutters during startup/loading, compare sync modes:
  ```sh
  WINEESYNC=0 WINEMSYNC=0 wine Game.exe
  # vs.
  WINEESYNC=0 WINEMSYNC=1 wine Game.exe
  ```

### 10.5 Retina 2× Scaling (`RetinaMode=N`)

On Retina displays, Wine may report a doubled window/backbuffer resolution (4×
pixel count), sharply reducing frame rates. Set `RetinaMode` to `N` in the
prefix registry:

```sh
wine reg add 'HKCU\Software\Wine\Mac Driver' /v RetinaMode /t REG_SZ /d N /f
```

### 10.6 Isolating Wine/FEX Faults vs. `dxmt9` Bugs

Run the game with SEH/error tracing and compare against builtin `WineD3D`:

```sh
WINEDEBUG=+seh wine Game.exe > /tmp/seh.log 2>&1
# A/B control with Wine's builtin d3d9:
WINEDLLOVERRIDES="d3d9=b" WINEDEBUG=err+all wine Game.exe > /tmp/wined3d.log 2>&1
```

- If the crash or hang reproduces with `WINEDLLOVERRIDES="d3d9=b"`, occurs
  before `dxmt9` / `winemetal_dxmt9.so` loads, or lands in `wow64.dll`
  (`Wow64PrepareForException` stack overflow), `libwow64fex.so`,
  `libarm64ecfex.dll`, or `xtajit.dll`, it is a Wine/FEX runtime issue rather
  than a `dxmt9` bug (for example, observed on CrossOver Preview 20261223 with
  *Street Fighter IV*, *S.T.A.L.K.E.R.: Call of Pripyat*, *UT2003 Demo*, and
  *Final Fantasy XI Benchmark 3*, as well as `SHW32.DLL` `.sdata` unaligned
  mapping `c000007b` in *Codecreatures Benchmark Pro*).
- To work around or isolate such runtime faults:
  1. Toggle FEX overrides (`FEX_X87REDUCEDPRECISION=0`, `FEX_DISKCACHE=0`,
     `FEX_DYNAMICL1CACHE=0`) to see whether the fault shifts or disappears.
  2. Retry on a different ARM64 runtime (for example, Hadron vs. CrossOver
     Preview).
  3. Cross-check on an `x86_64` Rosetta 2 engine (Sikarugir) to separate FEX
     bugs from application or `dxmt9` issues.

## 11. Direct3D 8.1 (`d3d8.dll`) Troubleshooting

`dxmt9`'s native `d3d8.dll` shim is **32-bit x86 only** and delegates lazily
at runtime via `LoadLibraryW(L"d3d9.dll")` + `GetProcAddress("Direct3DCreate9")`.

1. **Architecture and sibling files:** Keep `d3d8.dll`, `d3d9.dll`,
   `winemetal_dxmt9.dll`, `libc++.dll`, `libunwind.dll`, and the host
   `winemetal_dxmt9.so` together in the game executable directory. On ARM64
   Wine, pair `pe/x86/` with `unix/aarch64-unix/winemetal_dxmt9.so`; on
   x86_64 Wine, pair `pe/x86/` with `unix/x86_64-unix/winemetal_dxmt9.so`.
2. **DLL overrides and `dxwrapper` / `d3d8to9` conflicts:** Use native-first
   overrides when a launcher sets them:
   ```sh
   WINEDLLOVERRIDES="d3d8,d3d9=n,b"
   ```
   Do **not** use `d3d8=b` or `d3d9=b`. Remove or back up competing
   `dxwrapper.dll` / `dxwrapper.ini` / `d3d8to9` wrappers from the game folder
   (or pass `--d3d8 off` to `./install.sh` if you intentionally want to keep a
   third-party `d3d8.dll` mod or wrapper).
3. **Startup `rc=53` (`STATUS_DLL_NOT_FOUND`):** `d3d8.dll` imports
   `libc++.dll` and `libunwind.dll`, and some older games also require
   `dsound.dll` (or `winedxca.dll` when paired with DXCA-staged `dsound.dll`
   builds such as Sikarugir 11.0). Diagnose the exact missing module with:
   ```sh
   WINEDEBUG=err+module wine Game.exe 2>&1 | grep -E "import_dll|not found"
   ```
4. **Known CrossOver Preview 20261223 ARM64 runtime faults:** On stock
   CrossOver Preview 20261223 ARM64, *UT2003 Demo* and *FFXI Benchmark 3* hit
   the `wow64.dll+0x1c2d4` stack overflow, and *Codecreatures Benchmark Pro*
   exits `53` because `SHW32.DLL`'s `.sdata` section fails unaligned shared
   mapping (`c000007b`). Prefer **Hadron 0.4.1** (ARM64 + FEX) or an `x86_64`
   Rosetta 2 runtime for affected titles.
5. **High-FPS timer bugs and internal frame pacers:** Legacy D3D8 games can
   divide by zero when `dt_ms == 0` at high frame rates (for example,
   *X2: The Threat Rolling Demo* on Sikarugir 11.0 at `X2-Demo.exe+0xa398b`).
   Cap frame rate in `dxmt9.conf` (`d3d9.maxFrameRate = 120` or `60`). Other
   titles enforce their own internal 60 FPS `Sleep` / `NtDelayExecution` pacer
   (for example, *FFXI Benchmark 3*).
6. **A/B isolation against WineD3D:** Compare directly with Wine's builtin
   D3D8/D3D9 stack:
   ```sh
   WINEDLLOVERRIDES="d3d8=b;d3d9=b" WINEDEBUG=err+all wine Game.exe > /tmp/wined3d-d3d8.log 2>&1
   ```

## 12. Collecting Logs and Filing a Bug Report

Reproduce the issue with `Info`-level logging and Metal HUD enabled, and attach
both logs to a report using
[`.github/ISSUE_TEMPLATE/bug_report.md`](../.github/ISSUE_TEMPLATE/bug_report.md):

```sh
MTL_HUD_ENABLED=1 DXMT9_LOG_LEVEL=Info DXMT9_LOG_PATH=/tmp/dxmt9.log wine Game.exe > /tmp/game.log 2>&1
```

See [Configuration](configuration.md) for available user runtime knobs.
