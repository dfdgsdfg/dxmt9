dxmt9 App-Local Release Bundle
==============================

Requirements:
- Apple Silicon Mac running macOS 26 (Tahoe) or newer (Metal 4).
- A Wine runtime supporting `MemoryWineLoadUnixLibByName` and a qualified Metal
  surface path for app-local loading. (Wine 9 builds such as Sikarugir
  `sikarugir-cx-24.0.7` and `3Shain/wine v9.9-mingw` require the Wine builtin
  install lane documented in `docs/build.md`.)

Quick Install (app-local):
  ./install.sh "/path/to/game" --arch auto --backup

  For 32-bit x86 games, `install.sh` also installs the native Direct3D 8.1
  shim (`pe/x86/d3d8.dll` -> `d3d9.dll`) automatically when present in the
  bundle. Pass `--d3d8 off` to keep a third-party `d3d8.dll` wrapper/mod.

  Pass `--wine-prefix <prefix>` to set `RetinaMode=N` and (for FEX WoW64
  prefixes using `libwow64fex.dll` or FEX-backed `xtajit.dll`)
  `FEX_X87REDUCEDPRECISION=1` unless already configured (`--fex-x87 off`
  to skip).

  For native ARM64 Wine hosts (such as Wine 11.23+ ARM64 / ARM64EC builds):
    - 32-bit games (x86): `./install.sh "/path/to/game" --arch auto --backup`
      installs `pe/x86` plus the universal Mach-O `winemetal_dxmt9.so`.
    - 64-bit games: pass `--wine-arch arm64` (or `--arch arm64x` / `arm64ec`)
      to install the native-speed ARM64X hybrid (or ARM64EC) PE DLLs:
      ./install.sh "/path/to/game" --wine-arch arm64 --backup

Quick Uninstall:
  ./install.sh "/path/to/game" --uninstall

Wine Prefix Install (per-prefix, non-CrossOver):
  ./install.sh --wine-prefix "/path/to/prefix" [--wine-arch auto|x86_64|arm64] [--d3d8 auto|on|off] [--uninstall]
  (Stages native PE DLLs + winemetal_dxmt9.so into system32/syswow64 with
   `.dxmt9-bak` backups and a `.dxmt9-prefix` marker, sets DllOverrides
   `d3d9=native,builtin` and `d3d8=native,builtin` when installed, sets
   `RetinaMode=N`, and sets `FEX_X87REDUCEDPRECISION=1` on FEX WoW64 prefixes
   unless already configured. Requires `MemoryWineLoadUnixLibByName`.)

CrossOver Bottle Overlay (non-destructive, keeps CrossOver.app unmodified):
  ./install.sh --crossover "<BottleName>" [--crossover-app "/path/to/CrossOver.app"]
  ./install.sh --crossover "<BottleName>" --uninstall
  (Supports x86_64 CrossOver and ARM64 CrossOver Preview bottles, including
   `aarch64-windows` ARM64X and `i386-windows` builtin lanes. Sets bottle
   cxbottle.conf `CX_ROOT` to a symlink overlay under
   `~/Library/Application Support/dxmt9/CrossOverBottles/`, anchors `wineloader`,
   `wine` / `wine.app`, and `ntdll.so`, overlays builtin `d3d9.dll` +
   `winemetal_dxmt9.{dll,so}`, overlays `i386-windows/d3d8.dll` when present
   (skip with `--d3d8 off`), and stages `winemetal_dxmt9.dll` plus required
   MinGW runtime DLLs into `system32`/`syswow64`.)

NotProton Per-Game Steam Plugin (CrossOver Rosetta and ARM64/FEX runners):
  ./install.sh --notproton [--notproton-dir <dir>] [--wine-arch auto|x86_64|arm64] [--d3d8 auto|on|off] [--uninstall]
  (Installs zero-collision `variants/dxmt9-bridge.conf` with builtin-stamped
   `winemetal_dxmt9.{dll,so}` and `plugins/dxmt9.conf` with unstamped native
   `d3d9.dll`, `libc++.dll`, `libunwind.dll`, and optional 32-bit `d3d8.dll`.
   Restart Steam and enable "dxmt9" under Game -> Properties -> Compatibility.)

Clear Compiled Shader Cache:
  ./install.sh --clear-cache

Verify dxmt9 Loaded:
  MTL_HUD_ENABLED=1 DXMT9_LOG_LEVEL=Info wine Game.exe
  (If your launcher forces overrides, use `WINEDLLOVERRIDES="d3d8,d3d9=n,b"`
   for D3D8 titles or `WINEDLLOVERRIDES="d3d9=n,b"` for D3D9 titles.)

Optional Configuration & Troubleshooting:
  Copy `dxmt9.conf` next to Game.exe and uncomment desired options, or pass
  `DXMT9_CONFIG="d3d9.maxFrameRate=60; d3d9.presentInterval=0"`.
  32-bit D3D8.1 games read the same `dxmt9.conf` / `DXMT9_*` knobs.
  Full guides: docs/configuration.md and docs/troubleshooting.md.

If macOS Gatekeeper blocks downloaded files:
  xattr -dr com.apple.quarantine .
