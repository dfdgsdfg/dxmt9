# dxmt9

Direct3D 9 / 8.1 → Metal 4 direct translation layer for Wine on Apple Silicon
macOS, focused on classic Windows games (especially 32-bit).

dxmt9 translates Direct3D 9/8 directly into **Metal 4** — no Vulkan, MoltenVK, or SPIR-V
middle layer. Built specifically around the bottlenecks of 32-bit x86 titles
running under ARM64 Wine (FEX) and Rosetta 2 (while also supporting 64-bit
D3D9 apps via `x64` / `ARM64X`), and deploys per-game, per-prefix,
or as a non-destructive CrossOver bottle overlay.

## How it works

```
game.exe
  └─ d3d9.dll (PE)              D3D9 COM surface; records draws, state & constants
       ├─ shared UMA rings      lock-free shared command, upload, constant & query rings
       └─ winemetal_dxmt9.dll   Wine unixcall bridge (lifecycle & adaptive doorbell)
            └─ winemetal_dxmt9.so (unix)  DirectWire replay → Metal 4 + Direct AIR
                 └─ Metal 4 / CAMetalLayer
```

The PE side records D3D9 calls into flat, pointer-free POD records and
writes draw/upload/constant payloads directly into shared Apple Silicon
UMA rings; the unix side replays them directly into Metal 4 command
buffers and presents through `CAMetalLayer` via `winemac.drv`. Design
points, stated plainly:

- **Direct Metal 4 encoding.** Encodes D3D9 directly onto `MTL4CommandQueue` /
  `MTL4CommandBuffer` with TBDR pass lowering, `MTLHeap` / `MTLResidencySet`
  memory management, and `MTL4Compiler` with rolling `.delta` `MTL4Archive`
  pipeline caching.
- **Shared UMA rings.** Lock-free, cache-line-isolated shared
  command, upload, shader-constant, and query rings map directly into
  Apple Silicon UMA (`MTLStorageModeShared` / `MTLBuffer` GPU addresses) with monotonic 64-bit
  sequence waterlines, avoiding extra PE↔unix marshaling copies and per-call
  PE↔unix round-trips on the draw, constant, and dynamic-buffer hot paths.
- **Direct AIR shader backend.** Translates D3D9 SM1–3 bytecode and
  fixed-function pipelines through an SSA IR optimizer directly into
  Apple Silicon AIR bitcode (with an MSL fallback path).
- **Format-proven FP16 I/O & certified `_pp` ALU lowering.** Emits native `half4`
  texture sampling, `<=16-bit` render-target outputs, and subpass tile inputs
  by default across both Direct AIR and MSL where format ranges are proven
  lossless, plus a default-ON Lean 4–validated `D3DSPDM_PARTIALPRECISION` (`_pp`)
  ALU narrowing pass (`DXMT9_PP_FP16`, default `1`; set `0` to opt out;
  disabled in `strict` float emulation mode) guarded by backward/forward
  precision hazard closure.
- **Data-oriented hot paths and dual deployment.** Flat POD records,
  dense slot tables, and sequence-ID resource retirement avoid per-draw
  heap allocation. Ships for both app-local and Wine-builtin deployment
  across native ARM64 Wine (CrossOver Preview ARM64 / Hadron / ARM64 Wine) and x86_64 Wine
  (Rosetta 2 / Sikarugir).
- **Fast Sync presentation (`Async+DSync`).** For uncapped `VSync OFF`
  workloads, a decoupled 5-slot latest-frame presenter coalesces scene and
  present work into a single Metal 4 command buffer and paces only
  `CAMetalLayer` to display refresh (`60` / `120` Hz ProMotion / `144+` Hz)
  using `CAMetalDrawable.presentedTime` deadline late-latching — keeping
  game/render FPS unlocked while delivering flat, tear-free frame intervals at
  queue depth `1` (see
  [Presentation Modes & Pacing Spec](specs/backend/present/spec.md)).
- **FEX / ARM64 WoW64 PE optimizations.** 32-bit x86 PE DLLs are tuned for FEX
  software-TSO emulation under native ARM64 Wine: audited lock-free hot draw
  and binding paths live in a dedicated `.textnv` section stamped with PE
  `VolatileMetadata` (`.voltbl`) so FEX can safely relax redundant TSO memory
  barriers, paired with SSE4.1/4.2 codegen (no hot x87 `long double` or
  `cmpxchg8b`), epoch-pinned single-threaded COM bindings, and automatic
  `FEX_X87REDUCEDPRECISION=1` prefix setup in `install.sh`.
- **Lean 4–verified translation validation and TLA+ concurrency models.**
  The D3D9 bytecode → SSA IR → AIR/MSL lowering and TBDR pass-lowering stages
  are backed by **Lean 4–verified translation validators** (with soundness
  proofs in [`formal/lean/`](formal/lean/) and Lean-generated C++ policy
  tables), while the lock-free UMA rings, sequence-ID resource retirement, and
  TBDR hazards are model-checked in **TLA+ / TLC** ([`formal/tla/`](formal/tla/)).
  Proofs cover the modeled semantics and validator soundness rather than a
  verified C++ compiler extraction or Apple's GPU driver backend.

## Performance

Highlights from single-run Apple M1 (macOS 27.0.1) benchmarks using native
**ARM64 Wine (FEX)**. See [docs/performance_arm64.md](docs/performance_arm64.md)
for full ARM64 Wine (FEX) tables and provenance, and
[docs/performance_x86_64.md](docs/performance_x86_64.md) for **x86_64 Wine
(Rosetta 2)** results.

| Workload | API | dxmt9 (CrossOver Preview ARM64) | dxmt9 (Hadron 0.4.1) | DXVK / KosmicKrisp (Hadron 0.4.1) |
| --- | --- | ---: | ---: | ---: |
| 3DMark05 GT3 (`1024×768`) | D3D9 | `320.46` FPS | `214.68` FPS | `114.73` FPS |
| 3DMark06 HDR1 (`1280×800`) | D3D9 | `209.16` FPS | `160.77` FPS | `40.88` FPS |
| S.T.A.L.K.E.R.: CoP Rain (`1280×720`) | D3D9 | — | `172.62` avg FPS | `103.96` avg FPS |
| Unigine Heaven 4.0 High (`1280×720`) | D3D9 | — | `86.70` FPS | `45.87` FPS |
| UT2003 Demo Antalus (`800×600`) | D3D8.1 | — | `546.64` FPS | `194.17` FPS |
| Codecreatures Pro (`1440×900` / `1024×768`\*) | D3D8.1 | — | `179.3` avg FPS | `122.3` avg FPS |
| X2: The Threat Rolling Demo (`1024×768`) | D3D8.1 | —† | `523.54` Actual FPS | `182.52` HUD FPS |

\* Codecreatures rendered at `1440×900` on `dxmt9` and `1024×768` on
`DXVK / KosmicKrisp`.

† On CrossOver Preview ARM64, `X2` stalled at the static quote screen before
entering the 3D demo (`20,340` presents, static-screen `2669.90` Actual FPS,
`0.27 ms` median GPU; see
[docs/performance_arm64.md](docs/performance_arm64.md)).

All 17 ARM64 scenes (24 populated `dxmt9` cells), CrossOver Preview
MoltenVK/FEX caveats (`—` cells), and full provenance are recorded in
[docs/performance_arm64.md](docs/performance_arm64.md), and Rosetta 2 x86_64
results (CrossOver 26.3 and Gcenx Wine 11.16) are in
[docs/performance_x86_64.md](docs/performance_x86_64.md).

## Requirements

- **Apple Silicon Mac running macOS 26 (Tahoe) or newer** — `dxmt9` targets
  **Metal 4** (`MTLGPUFamilyMetal4`) as its sole GPU runtime (Intel Macs and
  macOS 15 or older are unsupported).
- dxmt9 prefers `ExtEscape`, `_macdrv_functions`, or flat `macdrv` exports
  when a Wine build provides them, and automatically falls back to its
  zero-config `winehq-owned-layer` AppKit/Objective-C `WineWindow` path on
  stripped upstream WineHQ / Heroic / Gcenx builds (no `winemac.so` patch
  required).

| Wine runtime | Works? | Notes |
| --- | --- | --- |
| CrossOver Preview (27 / ARM64 & Rosetta x86_64) | Yes | Verified on `20261223` (`27.0.0.41531`); app-local drop-in works zero-config on ARM64 (WoW64 x86 / ARM64EC) and Rosetta x86_64 without modifying the app bundle |
| [Hadron](https://github.com/Broyojo/hadron) | Yes | Native ARM64 Wine (WoW64 / FEX / ARM64EC) |
| [Sikarugir](https://github.com/Sikarugir-App) engines | Yes | x86_64 Wine under Rosetta 2 (older Wine 9 engines need the Wine builtin lane) |
| [Heroic Games Launcher](https://heroicgameslauncher.com) | Yes (`--wine-prefix` / app-local) | Zero-config `winehq-owned-layer` works on unmodified Heroic/Gcenx Wine builds (verified on `Wine-Staging-macOS-latest-DXMT` `wine-11.16`); no Wrapper Command needed (disable DXVK auto-install so it does not overwrite `d3d9.dll`, or use `--crossover` for CrossOver bottles) |
| Gcenx / stock WineHQ builds | Yes | Stripped `winemac.so` works via the zero-config `winehq-owned-layer` fallback (app-local x64 & x86 verified on unmodified Gcenx `Wine-Staging-macOS-latest-DXMT` `wine-11.16`) |
| Self-built Wine with the macdrv symbol-export patch | Yes | Reproducible-from-source path; see `specs/winemetal/requirements.md` §4 |
| CrossOver (stable / 26.x) | Yes (`--crossover` overlay) | Verified on `26.3` (`26.3.0.39832`); app-local drop-in is blocked (`ntdll.so` rejects `MemoryWineLoadUnixLibByName`), so use `./install.sh --crossover "<BottleName>"` for a non-destructive `CX_ROOT` bottle overlay that leaves `CrossOver.app` unmodified |
| [NotProton](https://github.com/NotProtonNot/NotProton) (Steam Play on macOS) | Yes (`--notproton` plugin) | Per-game Steam Compatibility toggles (`plugins/dxmt9.conf`) + zero-collision `variants/dxmt9-bridge.conf` on both Rosetta and FEX |

The **app-local** lane also requires a Wine build that supports
`MemoryWineLoadUnixLibByName`. Otherwise use the
[builtin lane](docs/build.md#install-lane-1-wine-runtime-builtin).

## Installation

Download the archive matching your Wine host architecture from
[Releases](https://github.com/dfdgsdfg/dxmt9/releases):

- `dxmt9-<version>-arm64-wine.tar.gz` — Native ARM64 Wine (CrossOver Preview ARM64, Hadron, ARM64 / ARM64EC Wine)
- `dxmt9-<version>-x86_64-wine.tar.gz` — x86_64 Wine under Rosetta 2 (Heroic / Gcenx / stock WineHQ, Sikarugir, CrossOver 26.x via `--crossover`, self-built x86_64 Wine)
- `dxmt9-app-local-<version>.tar.gz` — All-in-one universal bundle (both unix providers + universal Mach-O + all PE architectures)
- `dxmt9-<version>-notproton.tar.gz` / `.zip` — Standalone [NotProton](https://github.com/NotProtonNot/NotProton) Steam Play plugin package (`install-notproton.sh`)

Extract the archive and run the bundled installer:

```sh
./install.sh "/path/to/game" --arch auto --backup
```

For 64-bit games on native ARM64 Wine, pass `--wine-arch arm64` to install
the ARM64X / ARM64EC PE DLLs. For 32-bit games, `pe/x86/d3d8.dll` (the native
Direct3D 8.1 shim delegating to `d3d9.dll`) is installed automatically
alongside `d3d9.dll`; pass `--d3d8 off` to keep an existing third-party
`d3d8.dll` wrapper or mod.

Or copy manually (for example, a 32-bit D3D8/D3D9 game on ARM64 Wine):

```sh
GAME_DIR="/path/to/game"
cp pe/x86/d3d8.dll pe/x86/d3d9.dll pe/x86/winemetal_dxmt9.dll pe/x86/libc++.dll pe/x86/libunwind.dll "$GAME_DIR/"
cp unix/aarch64-unix/winemetal_dxmt9.so "$GAME_DIR/"
```

(Omit `d3d8.dll` for D3D9-only installs. On x86_64 Wine, copy
`unix/x86_64-unix/winemetal_dxmt9.so` and either `pe/x86/` for 32-bit games or
`pe/x64/` for 64-bit games.)

Then run the game through Wine as usual. Wine's default DLL search loads
`d3d8.dll` / `d3d9.dll` next to the executable; if your launcher forces an
override, use native-first:

```sh
WINEDLLOVERRIDES="d3d8,d3d9=n,b"
```

(Or `WINEDLLOVERRIDES="d3d9=n,b"` for D3D9-only games.) Do not use `d3d8=b` or
`d3d9=b` — it bypasses the app-local DLLs entirely.

### Individual Wine prefix install

To install `dxmt9` across an entire Wine prefix (without touching the Wine
runtime), run `install.sh` with `--wine-prefix` and no `<game-dir>`:

```sh
./install.sh --wine-prefix "/path/to/prefix"
```

This stages native PE DLLs plus sibling `winemetal_dxmt9.so` into
`drive_c/windows/system32` (64-bit / ARM64X) and `drive_c/windows/syswow64`
(32-bit WoW64, including `d3d8.dll` unless `--d3d8 off`), backs up existing
files as `.dxmt9-bak`, sets `DllOverrides` (`native,builtin`), `RetinaMode=N`,
and FEX `FEX_X87REDUCEDPRECISION=1` (updating `.reg` files offline if `wine` is
not on `PATH`), and requires a Wine runtime supporting
`MemoryWineLoadUnixLibByName`. To revert:

```sh
./install.sh --wine-prefix "/path/to/prefix" --uninstall
```

### CrossOver (stable / 26.x) bottle overlay

Unmodified CrossOver 26.x rejects app-local `MemoryWineLoadUnixLibByName`,
so `install.sh` provides a non-destructive bottle overlay (inspired by
[Mullion](https://github.com/dttdrv/mullion)) that leaves `CrossOver.app`
untouched and sets `"CX_ROOT"` in the bottle's `cxbottle.conf` (builtin
`i386-windows/d3d8.dll` is overlaid automatically when present; pass
`--d3d8 off` to skip it):

```sh
./install.sh --crossover "<BottleName>"
```

To remove the overlay and restore `cxbottle.conf` and system DLL backups:

```sh
./install.sh --crossover "<BottleName>" --uninstall
```

### NotProton per-game Steam plugin

For [NotProton](https://github.com/NotProtonNot/NotProton) (Steam Play on macOS
with CrossOver Rosetta or ARM64/FEX runners), `dxmt9` ships both a standalone
NotProton plugin archive (`dxmt9-<version>-notproton.{tar.gz,zip}` →
`install-notproton.sh`) and built-in `--notproton` support in `install.sh`:

```sh
# From a standard dxmt9 release archive:
./install.sh --notproton
# Or from a dedicated dxmt9-notproton archive:
./install-notproton.sh
```

This installs `variants/dxmt9-bridge.conf` (adding only `winemetal_dxmt9.so` +
builtin-stamped `winemetal_dxmt9.dll`, with zero CrossOver version pinning) and
`plugins/dxmt9.conf` (unstamped native `d3d9.dll`, `libc++.dll`,
`libunwind.dll`, and optional 32-bit `d3d8.dll`) into
`~/Library/Application Support/notproton/`. Restart Steam and enable
**dxmt9 → Enable dxmt9 Direct3D 9 → Metal 4** per game under
**Library → [Game] → Properties → Compatibility** (optional Direct3D 8.1 shim
and Fast Sync / VSync / `_pp` FP16 / float-emulation / MetalFX / HDR /
pass-lowering / borderless knobs can be toggled per game; turning `dxmt9` off
restores original runner DLLs automatically).

```sh
./install.sh --notproton --uninstall
```

### Heroic Games Launcher (macOS)

Heroic does not have a third-party plugin system, so the cleanest per-game way
to enable `dxmt9` on Heroic Wine builds (such as Gcenx
`Wine-Staging-macOS-latest-DXMT`, which supports `MemoryWineLoadUnixLibByName`
and coexists with DXMT for DX10/11) is the per-prefix `--wine-prefix` install:

1. Open **Game → Settings → Wine** in Heroic and disable **Auto Install/Update
   DXVK** so Heroic does not overwrite `d3d9.dll` on launch (DXMT for DX10/11
   can stay enabled).
2. Run `install.sh` against the game's Heroic prefix (check the path in
   Heroic's game settings; typically under
   `~/Games/Heroic/Prefixes/default/<Game>`):

   ```sh
   ./install.sh --wine-prefix ~/Games/Heroic/Prefixes/default/<Game> [--d3d8 off]
   ```

   This stages native PE DLLs plus sibling `winemetal_dxmt9.so` into
   `drive_c/windows/system32` and `drive_c/windows/syswow64` and configures
   `DllOverrides`, `RetinaMode=N`, and FEX `FEX_X87REDUCEDPRECISION=1`. No
   **Wrapper Command** is required.
3. Optionally add `MTL_HUD_ENABLED=1` or `DXMT9_*` environment variables (such
   as `DXMT9_ASYNC_PRESENT`, `DXMT9_METALFX_SPATIAL`, `DXMT9_HDR`, or
   `DXMT9_CONFIG`) under **Game → Settings → Advanced → Environment Variables**.

To uninstall and restore the prefix backups:

```sh
./install.sh --wine-prefix ~/Games/Heroic/Prefixes/default/<Game> --uninstall
```

Alternatives for Heroic:

- **App-local game folder install:** run
  `./install.sh "/path/to/game" --arch auto --backup --wine-prefix ~/Games/Heroic/Prefixes/default/<Game>`
  to scope `dxmt9` to a single game directory.
- **CrossOver bottle in Heroic:** if the game uses a CrossOver bottle, use
  `./install.sh --crossover "<BottleName>"` instead.
- **Older Wine 9 runners without `MemoryWineLoadUnixLibByName`:** use the Wine
  builtin install lane (`bash scripts/install/install_heroic_wine.sh --prefix <prefix>`,
  see [docs/build.md](docs/build.md)).

### Verifying installation

Launch the game with Metal HUD or `Info`-level logging to confirm Wine loaded
`dxmt9` instead of falling back to WineD3D:

```sh
MTL_HUD_ENABLED=1 DXMT9_LOG_LEVEL=Info
```

### Uninstalling (app-local)

Run `./install.sh "/path/to/game" --uninstall` to remove dxmt9-owned files
(`d3d9.dll`, `winemetal_dxmt9.dll`, `winemetal_dxmt9.so`, `libc++.dll`,
`libunwind.dll`, and dxmt9-owned `d3d8.dll`) and restore any `.dxmt9-bak`
backups. Foreign/third-party `d3d8.dll` files without a backup are preserved.

## Configuration & Troubleshooting

- **Configuration**: Copy `dxmt9.conf` next to the game executable or pass
  `DXMT9_CONFIG="d3d9.presentInterval=0; d3d9.maxFrameRate=60"`; 32-bit
  Direct3D 8.1 titles read the exact same knobs via `d3d9.dll`. See
  [docs/configuration.md](docs/configuration.md).
- **Shader cache cleanup**: Run `./install.sh --clear-cache` (or launch once
  with `DXMT9_CLEAR_SHADER_CACHE=1`).
- **Troubleshooting**: Covers WineD3D fallback, Gatekeeper quarantine, ARM64
  FEX tuning, `dxwrapper` conflicts, missing `libc++.dll`/`dsound.dll`, and
  CrossOver Preview ARM64 D3D8 runtime caveats. See
  [docs/troubleshooting.md](docs/troubleshooting.md).

## Building from source

Toolchain setup, both deployment lanes, manual install layouts, and the
repository map are in [docs/build.md](docs/build.md). CI builds and
tests every push; releases are packaged by
[`.github/workflows/release.yml`](.github/workflows/release.yml).

## Credits & Acknowledgments

dxmt9 is an independent clean-room implementation (not forked from or
affiliated with DXMT, DXVK, or Wine), but it stands squarely on the shoulders
of years of open-source graphics, emulation, and formal-methods work across
the Wine and Apple Silicon communities:

- **[DXMT](https://github.com/3Shain/dxmt)** (Feifan He / 3Shain and
  CodeWeavers) — for pioneering direct Direct3D-to-Metal translation under
  Wine on Apple Silicon, demonstrating the `winemetal` PE/unixlib bridge
  model and direct AIR emission, and defining the D3D11 ↔ D3D9Ex
  shared-texture interop layout (`SharedResourceData`) that dxmt9 targets.
- **[DXVK](https://github.com/doitsujin/dxvk)** and the original **D9VK**
  work (Philip Rebohle, Joshua Ashton, Robin Kertels, Jeffrey Ellison, and
  contributors) — for setting the standard for D3D9 compatibility engineering,
  drop-in `d3d9.dll` ergonomics, `d3d9.*` configuration conventions, and the
  per-application compatibility profile catalog referenced by dxmt9.
- **[Wine](https://www.winehq.org)**, **WineD3D**, and **`winemac.drv`**
  (WineHQ, CodeWeavers, and contributors) — for the Windows compatibility
  layer, PE/unixlib ABI, macOS windowing integration, and the D3D9
  conformance suite used as our behavioral oracle.
- **[HedgehogWSI](https://github.com/masterhej/HedgehogWSI)** (Aleksandr
  Oreshkin / `@masterhej`) — for the architectural inspiration behind dxmt9's
  decoupled Fast Sync presenter (`dxmt9.asyncPresent`) and opt-in closed-loop
  low-latency VSync JIT pacer (`dxmt9.lowLatencyPacer`).
- **[applegpu](https://github.com/dougallj/applegpu)** (Dougall Johnson) —
  for documenting the Apple Silicon AGX GPU ISA and providing the offline
  disassembler used in our shader codegen audits (`subprojects/applegpu`).
- **[Perfetto](https://github.com/google/perfetto)** (Google / Android Open
  Source Project) — for the in-engine timeline tracing SDK
  (`subprojects/perfetto`).

Thanks also to the broader Apple Silicon Wine, emulation, compiler, and
verification ecosystems that make running and verifying dxmt9 possible:
**[Sikarugir](https://github.com/Sikarugir-App)**,
**[Gcenx](https://github.com/Gcenx)**,
**[CrossOver](https://www.codeweavers.com/crossover)** (CodeWeavers),
**[FEX](https://github.com/FEX-Emu/FEX)**,
**[llvm-mingw](https://github.com/mstorsjo/llvm-mingw)** (Martin Storsjö),
**[Mesa / KosmicKrisp](https://gitlab.freedesktop.org/mesa/mesa)**,
**[MoltenVK](https://github.com/KhronosGroup/MoltenVK)**,
**[Lean 4](https://github.com/leanprover/lean4)**,
**[TLA+ / TLC / TLAPS](https://github.com/tlaplus/tlaplus)**,
**[GenMC](https://github.com/MPI-SWS/genmc)** (MPI-SWS), Microsoft's
Direct3D 9 documentation, and Apple's Metal documentation.

### Agentic coding

dxmt9 was developed heavily with agentic coding workflows. Early prototypes
and partial implementations used OpenAI and Anthropic models, though most of
that early work remained experimental. The large-scale codebase development
was carried out primarily with Neon, while Opus, Neon, and Astra (among
others) were used for adversarial review and debugging.

## License

[GNU LGPL v2.1 or later](LICENSE)

Third-party subproject notices, optional external verification tools, design
attributions, and non-affiliation disclaimers are documented in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
