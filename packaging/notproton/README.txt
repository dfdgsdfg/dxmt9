dxmt9 — NotProton Plugin Package
=================================

Per-game Direct3D 9 / 8.1 -> Metal 4 translation plugin for NotProton
(supports both CrossOver ARM64/FEX and CrossOver Rosetta x86_64 runners on
Apple Silicon Macs running macOS 26 Tahoe or newer).

Contents
--------
  plugins/dxmt9.conf            Steam Compatibility panel plugin & DXMT9_* controls
  variants/dxmt9-bridge.conf    Zero-collision runner variant (winemetal_dxmt9.{so,dll})
  dxmt9/bridge/                 Signed winemetal_dxmt9.so + builtin-stamped winemetal_dxmt9.dll
  dxmt9/d3d9/                   Unstamped native d3d9.dll + libc++.dll + libunwind.dll
  dxmt9/d3d8/                   Unstamped native 32-bit d3d8.dll -> d3d9.dll shim (optional)
  install-notproton.sh          Automated installer / uninstaller

Install
-------
  1. Quit any running games and fully quit Steam.
  2. Run:
       ./install-notproton.sh
     (Or manually copy plugins/dxmt9.conf, variants/dxmt9-bridge.conf, and dxmt9/
      into ~/Library/Application Support/notproton/.)
  3. Reopen Steam -> Library -> [Game] -> Properties -> Compatibility:
       - Choose a CrossOver Rosetta or FEX runner.
       - Enable "dxmt9 -> Enable dxmt9 Direct3D 9 -> Metal 4".
       - Optionally enable "Direct3D 8.1 shim (d3d8.dll)" for 32-bit D3D8 titles
         (leave off if using a third-party d3d8 wrapper or mod).
       - Tune Fast Sync, VSync override, _pp FP16, float emulation, MetalFX,
         HDR, pass lowering, or borderless mode per game.

If macOS Gatekeeper blocks downloaded files:
  xattr -dr com.apple.quarantine .

Notes
-----
  - Because variants/dxmt9-bridge.conf adds only new bridge files
    (winemetal_dxmt9.so and winemetal_dxmt9.dll), it never replaces CrossOver's
    own files and works across CrossOver updates without version pinning.
  - Disabling "dxmt9" for a game automatically restores the runner's original
    d3d9.dll / d3d8.dll on next launch.

Uninstall
---------
  ./install-notproton.sh --uninstall
