# Troubleshooting dxmt9

Common setup, compatibility, shader-cache, and log-collection checks for
running Direct3D 9 games with `dxmt9`.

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

## 5. Black Window or `CreateDevice` Fails (`winemac.so` Stripped)

`dxmt9` attaches its `CAMetalLayer` through `_macdrv_functions` exported by
`winemac.so`. Runtimes where `winemac.so` is stripped (Heroic / Gcenx `Wine-11.x`
builds) or incompatible wrappers (CrossOver, GPTK 1.1) cannot attach a Metal
layer.

Use a supported runtime listed in [README.md](../README.md#requirements):
`sikarugir-cx-24.0.7`, `3Shain/wine v9.9-mingw`, or self-built Wine with the
macdrv symbol-export patch.

## 6. Unsupported macOS Version or Hardware (Metal 4 Required)

`dxmt9` requires **Apple Silicon** and **macOS 26 (Tahoe) or newer**
(`MTLGPUFamilyMetal4`). Intel Macs and macOS 15 or older are unsupported and
fail device initialization.

## 7. 32-Bit (WoW64) Games Fail to Launch

- Use `pe/x86/` DLLs (`d3d9.dll`, `winemetal_dxmt9.dll`, `libc++.dll`,
  `libunwind.dll`) paired with the host `unix/x86_64-unix/winemetal_dxmt9.so`.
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

## 10. Collecting Logs and Filing a Bug Report

Reproduce the issue with `Info`-level logging and Metal HUD enabled, and attach
both logs to a report using
[`.github/ISSUE_TEMPLATE/bug_report.md`](../.github/ISSUE_TEMPLATE/bug_report.md):

```sh
MTL_HUD_ENABLED=1 DXMT9_LOG_LEVEL=Info DXMT9_LOG_PATH=/tmp/dxmt9.log wine Game.exe > /tmp/game.log 2>&1
```

See [Configuration](configuration.md) for available user runtime knobs.
