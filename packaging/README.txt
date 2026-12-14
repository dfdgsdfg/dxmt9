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

Quick Uninstall:
  ./install.sh "/path/to/game" --uninstall

Clear Compiled Shader Cache:
  ./install.sh --clear-cache

Verify dxmt9 Loaded:
  MTL_HUD_ENABLED=1 DXMT9_LOG_LEVEL=Info wine Game.exe

Optional Configuration:
  Copy `dxmt9.conf` next to Game.exe and uncomment desired options, or pass
  `DXMT9_CONFIG="d3d9.maxFrameRate=60; d3d9.presentInterval=0"`.

If macOS Gatekeeper blocks downloaded files:
  xattr -dr com.apple.quarantine .
