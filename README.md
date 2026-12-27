# dxmt9

Direct3D 9 → Metal 4 translation layer for Wine on Apple Silicon macOS.

dxmt9 translates D3D9 API calls from Windows applications running under
Wine directly into **Metal 4** — no Vulkan or MoltenVK middle layer. It
implements `IDirect3D9`, `IDirect3D9Ex`, `IDirect3DDevice9`, and
`IDirect3DDevice9Ex`, and ships as a drop-in `d3d9.dll` you place next to
the game, in the style of DXVK.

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
- **Data-oriented hot paths and dual deployment.** Flat POD records,
  dense slot tables, and sequence-ID resource retirement avoid per-draw
  heap allocation. Ships for both app-local and Wine-builtin deployment
  across native ARM64 Wine (CrossOver Preview ARM64 / Hadron / ARM64 Wine) and x86_64 Wine
  (Rosetta 2 / Sikarugir).
- **Lean 4–verified translation validation and TLA+ concurrency models.**
  The D3D9 bytecode → SSA IR → AIR/MSL lowering and TBDR pass-lowering stages
  are backed by **Lean 4–verified translation validators** (with soundness
  proofs in [`formal/lean/`](formal/lean/) and Lean-generated C++ policy
  tables), while the lock-free UMA rings, sequence-ID resource retirement, and
  TBDR hazards are model-checked in **TLA+ / TLC** ([`formal/tla/`](formal/tla/)).
  Proofs cover the modeled semantics and validator soundness rather than a
  verified C++ compiler extraction or Apple's GPU driver backend.

## Performance

Measured on **2026-12-25–27** on Apple M1 using native **ARM64 Wine (FEX)**.
Each value comes from one run, so treat small differences as inconclusive. For
**x86_64 Wine (Rosetta 2)** benchmarks (CrossOver 26.3, CrossOver Preview
x86_64, Gcenx Wine 11.16, and Sikarugir 11.0), see
[docs/performance_x86_64.md](docs/performance_x86_64.md).

### 3DMark, Street Fighter IV, and Unigine Heaven

Average FPS from the 3DMark `.3dr` file, the Street Fighter IV result screen,
or the Unigine Heaven `log.html` Phoronix summary.

| Workload | Resolution | dxmt9 (CrossOver Preview ARM64 + FEX 2611.1) | DXVK / KosmicKrisp (CrossOver Preview ARM64 + FEX 2611.1) | dxmt9 (Hadron 0.4.1) | DXVK / KosmicKrisp (Hadron 0.4.1) |
| --- | ---: | ---: | ---: | ---: | ---: |
| 3DMark05 GT1 | 1024×768 | `97.92` | `95.07` | `98.82` | `86.77` |
| 3DMark05 GT2 | 1024×768 | `74.65` | `74.79` | `76.69` | `69.37` |
| 3DMark05 GT3 | 1024×768 | `193.23` | `125.04` | `194.40` | `114.73` |
| 3DMark06 GT1 | 1280×800 | `66.42` | `62.18` | `67.11` | `56.75` |
| 3DMark06 GT2 | 1280×800 | `73.10` | `66.98` | `73.42` | `62.60` |
| 3DMark06 HDR1 | 1280×800 | `145.13` | `42.05` | `146.12` | `40.88` |
| 3DMark06 HDR2 | 1280×800 | `80.60` | `48.12` | `80.76` | `46.08` |
| Street Fighter IV | 1280×800 | `280.25` | `13.57` | `256.75` | `13.31` |
| Unigine Heaven 4.0 (High) | 1280×720 | `78.30` | `43.35` | `75.40` | `45.87` |

The low DXVK / KosmicKrisp result in Street Fighter IV reproduces on CrossOver
Preview ARM64 + FEX (`13.57 FPS`), Hadron 0.4.1 (`13.31 FPS`, `App: 7.38GB`,
consistent with the 2026-12-16 run), and Sikarugir 11.0 under Rosetta 2 (see
[docs/performance_x86_64.md](docs/performance_x86_64.md)); the root cause is
unknown.

### S.T.A.L.K.E.R.: Call of Pripyat

Minimum / average / maximum FPS from the benchmark's `.result` file at
1280×720.

| Scene | dxmt9 (CrossOver Preview ARM64 + FEX 2611.1) | DXVK / KosmicKrisp (CrossOver Preview ARM64 + FEX 2611.1) | dxmt9 (Hadron 0.4.1) | DXVK / KosmicKrisp (Hadron 0.4.1) |
| --- | ---: | ---: | ---: | ---: |
| Day | `60.43` / `134.03` / `228.08` | `64.39` / `87.68` / `99.67` | `59.64` / `121.20` / `180.84` | `65.52` / `88.06` / `99.45` |
| Night | `48.69` / `142.55` / `302.82` | `49.67` / `100.24` / `134.86` | `56.93` / `130.93` / `230.96` | `54.85` / `98.23` / `120.86` |
| Rain | `65.54` / `160.88` / `309.89` | `44.80` / `105.87` / `134.72` | `60.07` / `148.18` / `256.20` | `74.54` / `103.96` / `123.28` |
| Sunshafts | `50.54` / `126.10` / `198.95` | `44.67` / `81.74` / `96.16` | `51.83` / `114.47` / `160.27` | `57.39` / `79.34` / `90.33` |

Unmodified CrossOver Preview `20261223` (`27.0.0.41531`,
`wine-12.0-rc2-8967-ga92c2647f93`) bundles `FEX-2604` (which hits a `wow64.dll`
stack overflow on Street Fighter IV and Call of Pripyat) and `DXVK / MoltenVK`
(`cxaddon-1.10.3` / MoltenVK `0.2.2018`, which fails Metal shader compilation on
macOS 27.0.1). Both CrossOver Preview ARM64 columns were measured through a
non-destructive `CX_ROOT` overlay that leaves `CrossOver Preview.app`
untouched, overlaying `FEX-2611.1-15-gb7e58c1` (from Hadron 0.4.2) and, for
the DXVK comparison lane, the arm64 Vulkan loader (`libvulkan.1.dylib` from
Hadron 0.4.1 staged as `libMoltenVK.dylib`) routing to LunarG `1.4.370.0`
`KosmicKrisp 26.99.99`.

### Provenance

| Item | Version or setting |
| --- | --- |
| Machine | MacBook Air, Apple M1 (8-core GPU), 16 GB, macOS 27.0.1 |
| Wine (CrossOver Preview ARM64 + FEX) | CrossOver Preview 20261223 (27.0.0.41531; `wine-12.0-rc2-8967-ga92c2647f93`) + non-destructive `CX_ROOT` overlay (`Hadron 0.4.2` `FEX-2611.1-15-gb7e58c1`, `FEX_DISKCACHE=1`, `FEX_X87REDUCEDPRECISION=1`, `legacy-macdrv-symbols`; DXVK lane additionally overlays Hadron 0.4.1 `libvulkan.1.dylib` → `libMoltenVK.dylib`) |
| Wine (Hadron) | [Hadron 0.4.1](https://github.com/Broyojo/hadron/releases/tag/v0.4.1) (Wine 11.22, ARM64 host, FEX 2611.1, `FEX_DYNAMICL1CACHE=0`, `FEX_X87REDUCEDPRECISION=1`) |
| dxmt9 | `v0.2.2-6-g88f7a38c+` (PE) / `v0.2.2-9-g2cdcfb06+` (unixlib) on CrossOver Preview ARM64 + FEX; `v0.1.1-56-g13eb36db+` (release ThinLTO; Heaven includes `d3d9_vidmem_accounting.hpp` fix) on Hadron 0.4.1 |
| DXVK | `v3.2.1` (`v3.2.1-gplasync`, Sikarugir macOS build, `DXVK_ASYNC` unset) |
| KosmicKrisp | LunarG Vulkan SDK `1.4.370.0` (`KosmicKrisp 26.99.99`, `arm64`) on both CrossOver Preview ARM64 + FEX and Hadron 0.4.1 |
| Presentation | VSync off |
| Wine sync | `WINEESYNC=0`; `WINEMSYNC=1` for Street Fighter IV on `dxmt9` (CrossOver Preview ARM64 + FEX) and on Hadron 0.4.1 (`0` elsewhere, including Street Fighter IV on DXVK / KosmicKrisp CrossOver Preview ARM64 + FEX where `WINEMSYNC=1` deadlocked on `wine-12.0-rc2` before menu input) |
| 3DMark06 resolution | 16:10 mode filter (`d3d9.forceAspectRatio=16:10`) |
| Call of Pripyat | D3D9 High, `renderer_r2.5`, `-max-threads 2`, `snd_targets 32`, `snd_efx off` |
| Unigine Heaven 4.0 | D3D9, High, `sound_app=null`, Phoronix 26-scene sweep |
| Cooldown | At least 60 seconds between runs, then all monitored sensors at 50 °C or less |

Other settings were left at their defaults, and shader caches were not
equalized between `dxmt9` and `DXVK / KosmicKrisp`.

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
| Heroic / Gcenx / stock WineHQ builds | Yes | Stripped `winemac.so` works via the zero-config `winehq-owned-layer` fallback (app-local x64 & x86 verified on unmodified Gcenx `Wine-Staging-macOS-latest-DXMT` `wine-11.16`) |
| Self-built Wine with the macdrv symbol-export patch | Yes | Reproducible-from-source path; see `specs/winemetal/requirements.md` §4 |
| CrossOver (stable / 26.x) | Yes (`--crossover` overlay) | Verified on `26.3` (`26.3.0.39832`); app-local drop-in is blocked (`ntdll.so` rejects `MemoryWineLoadUnixLibByName`), so use `./install.sh --crossover "<BottleName>"` for a non-destructive `CX_ROOT` bottle overlay that leaves `CrossOver.app` unmodified |

The **app-local** lane also requires a Wine build that supports
`MemoryWineLoadUnixLibByName`. Otherwise use the
[builtin lane](docs/build.md#install-lane-1-wine-runtime-builtin).

## Installation

Download the archive matching your Wine host architecture from
[Releases](https://github.com/dfdgsdfg/dxmt9/releases):

- `dxmt9-<version>-arm64-wine.tar.gz` — Native ARM64 Wine (CrossOver Preview ARM64, Hadron, ARM64 / ARM64EC Wine)
- `dxmt9-<version>-x86_64-wine.tar.gz` — x86_64 Wine under Rosetta 2 (Heroic / Gcenx / stock WineHQ, Sikarugir, CrossOver 26.x via `--crossover`, self-built x86_64 Wine)
- `dxmt9-app-local-<version>.tar.gz` — All-in-one universal bundle (both unix providers + universal Mach-O + all PE architectures)

Extract the archive and run the bundled installer:

```sh
./install.sh "/path/to/game" --arch auto --backup
```

For 64-bit games on native ARM64 Wine, pass `--wine-arch arm64` to install
the ARM64X / ARM64EC PE DLLs.

Or copy manually (for example, a 32-bit game on ARM64 Wine):

```sh
GAME_DIR="/path/to/game"
cp pe/x86/d3d9.dll pe/x86/winemetal_dxmt9.dll pe/x86/libc++.dll pe/x86/libunwind.dll "$GAME_DIR/"
cp unix/aarch64-unix/winemetal_dxmt9.so "$GAME_DIR/"
```

(On x86_64 Wine, copy `unix/x86_64-unix/winemetal_dxmt9.so` and either
`pe/x86/` for 32-bit games or `pe/x64/` for 64-bit games.)

Then run the game through Wine as usual. Wine's default DLL search loads
the `d3d9.dll` next to the executable; if your launcher forces an
override, use native-first:

```sh
WINEDLLOVERRIDES="d3d9=n,b"
```

Do not use `d3d9=b` — it bypasses the app-local DLLs entirely.

### CrossOver (stable / 26.x) bottle overlay

Unmodified CrossOver 26.x rejects app-local `MemoryWineLoadUnixLibByName`,
so `install.sh` provides a non-destructive bottle overlay (inspired by
[Mullion](https://github.com/dttdrv/mullion)) that leaves `CrossOver.app`
untouched and sets `"CX_ROOT"` in the bottle's `cxbottle.conf`:

```sh
./install.sh --crossover "<BottleName>"
```

To remove the overlay and restore `cxbottle.conf` and system DLL backups:

```sh
./install.sh --crossover "<BottleName>" --uninstall
```

### Verifying installation

Launch the game with Metal HUD or `Info`-level logging to confirm Wine loaded
`dxmt9` instead of falling back to WineD3D:

```sh
MTL_HUD_ENABLED=1 DXMT9_LOG_LEVEL=Info
```

### Uninstalling (app-local)

Remove `d3d9.dll`, `winemetal_dxmt9.dll`, `winemetal_dxmt9.so`, `libc++.dll`,
and `libunwind.dll` from `$GAME_DIR` (and remove any `WINEDLLOVERRIDES` you
added) to restore the Wine prefix's previous D3D9 behavior.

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
  opt-in decoupled asynchronous presenter (`dxmt9.asyncPresent`) and
  closed-loop low-latency VSync JIT pacer (`dxmt9.lowLatencyPacer`).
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
