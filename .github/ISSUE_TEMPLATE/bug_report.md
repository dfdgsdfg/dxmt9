---
name: Bug report
about: Report crashes, rendering issues, or regressions
title: ''
labels: ''
assignees: ''

---

Please describe your issue as accurately as possible. Screenshots or short video clips are very helpful for rendering bugs.

### Software information
- Game name:
- Architecture: (32-bit / 64-bit)
- Store / launcher: (e.g. GOG, Steam, standalone)
- Mods / addons / overlays:
- In-game graphics settings:

### System information
- Mac model & Apple Silicon chip / RAM: (e.g. M1 16 GB)
- macOS version: (must be macOS 26 Tahoe or newer)
- Wine runtime & version: (e.g. `sikarugir-cx-24.0.7`, `3Shain/wine v9.9-mingw`, self-built)
- dxmt9 version / commit:
- Install lane: (builtin / app-local)

### Runtime configuration
List any `DXMT9_*` environment variables (or `dxmt9.conf` settings) used:

```text

```

### Description & steps to reproduce
1.
2.
3.

Expected behavior:

Actual behavior:

### Pre-report checks & log files
- [ ] Confirmed this is not a macOS Gatekeeper quarantine block or stripped `winemac.so` runtime (see `docs/troubleshooting.md`).
- [ ] If upgrading dxmt9, tested after clearing cached shader archives (`rm -f "$HOME/Library/Caches/dxmt9"/dxmt9-shaders-v*.metallib-archive*`).

Please reproduce with logging enabled and attach both the dxmt9 log and Wine console output:

```sh
MTL_HUD_ENABLED=1 DXMT9_LOG_LEVEL=Info DXMT9_LOG_PATH=/tmp/dxmt9.log wine Game.exe > /tmp/game.log 2>&1
```

- Attach `/tmp/dxmt9.log`
- Attach `/tmp/game.log`
