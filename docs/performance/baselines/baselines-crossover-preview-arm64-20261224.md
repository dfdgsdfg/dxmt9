---
domain: baselines
workload: 3DMark05 + 3DMark06 (SFIV + STALKER CoP blocked on Preview 20261223)
title: "dxmt9 on CrossOver Preview 20261223 ARM64 on Apple M1"
type: experiment
status: provisional
updated: 2026-12-25
source: experiments/output/benchmarks-cxprev-20261224-dxmt9
related: docs/performance/baselines/overview.md, docs/performance/baselines/baselines-hadron-arm64-20261216.md, README.md
---

# dxmt9 on CrossOver Preview 20261223 ARM64 on Apple M1

On 2026-12-24, seven 3DMark05 and 3DMark06 scenes were collected once each
with `dxmt9` on a 16 GB M1 MacBook Air running CrossOver Preview 20261223. The
values are single observations with no measured noise band.

## Run conditions

- Machine and OS: MacBook Air, Apple M1 (8-core GPU), 16 GB, macOS 27.0.1.
- Wine: `CrossOver Preview 20261223 (27.0.0.41531; wine-12.0-rc2-8967-ga92c2647f93, ARM64 host, x86 guests through FEX WoW64)`,
  launched through a local shim without modifying the signed app bundle.
- Runtime settings: `perf` profile, `CX_COMPATDB_DISABLED=1`, `WINEESYNC=0`,
  `WINEMSYNC=0`, `RetinaMode=N`, `FEX_DISKCACHE=1`,
  `FEX_X87REDUCEDPRECISION=1`, `FEX_DYNAMICL1CACHE` unset, `MTL_HUD_ENABLED=0`,
  `legacy-macdrv-symbols` layer acquisition, and `abi-hash handshake OK (0x33390a78c9df0711)`.
  3DMark06 used `d3d9.forceAspectRatio=16:10`.
- `dxmt9` build: `v0.1.1-56-g13eb36db` (commit `13eb36db`, release + ThinLTO
  app-local). All runs used the same staged binaries (`inputs.json`):
  - `d3d9.dll`: `1,515,008` bytes, SHA-256 `95b6898a47a7cffa7762121f5508e0f39774e3f385a7c5181a87d3739e7b4d99`
  - `winemetal_dxmt9.dll`: `111,616` bytes, SHA-256 `2a564b0070f5bde2a0f0271e3259565c9fea8ffa0dba49c8222ab7639f53c6e0`
  - `winemetal_dxmt9.so` (source): `11,428,864` bytes, SHA-256 `9420af73a405ba33ebeb300d528ed75116f8c67ec10bc4ed6c19afcfee7531c0`
  - `winemetal_dxmt9.so` (ad-hoc signed in prefix): SHA-256 `23c4442d7da5b2a6805dae7836367d72e9719d8db0ca9426998d19062346c4b7`
- Cooldown: at least 60 seconds between scenes and all monitored sensors at
  `<= 50 °C` (`thermal_state = 0`). The highest pre-launch reading across the
  seven qualified runs was `49.89 °C` (`05-gt3`, `pACC MTR Temp Sensor2`).

## Results

| Workload | Resolution | FPS | GPU CB p50 (ms) | Presents | Source |
| --- | ---: | ---: | ---: | ---: | --- |
| 3DMark05 GT1 | 1024x768 | `145.73` | `3.225` | 15,117 | `.3dr` |
| 3DMark05 GT2 | 1024x768 | `129.93` | `4.268` | 8,071 | `.3dr` |
| 3DMark05 GT3 | 1024x768 | `251.29` | `2.128` | 19,104 | `.3dr` |
| 3DMark06 GT1 | 1280x800 | `102.01` | `4.284` | 11,707 | `.3dr` |
| 3DMark06 GT2 | 1280x800 | `112.51` | `2.078` | 7,948 | `.3dr` |
| 3DMark06 HDR1 | 1280x800 | `173.42` | `4.938` | 14,910 | `.3dr` |
| 3DMark06 HDR2 | 1280x800 | `131.52` | `4.107` | 9,935 | `.3dr` |

All seven runs reported zero GPU command-buffer errors and zero pipeline build
failures, and all seven onscreen captures (`actual.png`) were visually verified.
Depth/shadow-only color-attachment stripping was active across the runs (e.g.
`133,000 / 372,757` render passes in 3DMark06 GT1 and `62,281 / 316,665` in
3DMark05 GT3), and dead clear pass culling fired in 3DMark06 GT2 (`5,456`
culled).

## Blocked workloads and omitted comparisons

- **Street Fighter IV Benchmark:** Deterministically stalled on the CAPCOM logo
  at frames 36–38 (`0.50 s`) across `WINEMSYNC=1`/`0`, `winegstreamer=`, and
  `DXMT9_BORDERLESS=0`. Disabling Hadron FEX overrides (`FEX_DISKCACHE=0`,
  `FEX_X87REDUCEDPRECISION=0`, `FEX_DYNAMICL1CACHE=0`, with or without
  `quartz,qasf,wmvcore,winegstreamer=`) delayed the stall to frames 109–112
  (`2.86–2.88 s`). CrossOver Preview 20261223's builtin `WineD3D` (`d3d9=b`)
  also froze on a black window (`text=""`). Under `WINEDEBUG=+seh`, worker
  thread `0170` hit `EXCEPTION_ACCESS_VIOLATION` in 32-bit `ntdll.dll+0x4d7ce`
  (`ZwQueryInformationFile` WoW64 thunk) writing to 64-bit `0x00007FF2D12BFFF0`
  at `pc=0x6f77b93036fc` (`xtajit.dll`), cascading into a `wow64.dll` stack
  overflow while `dxmt9` encode and compile threads remained idle.
- **S.T.A.L.K.E.R.: Call of Pripyat:** Under CrossOver Preview 20261223's
  `FEX-2604-1574-g80a72fd` (`FEX_DISKCACHE=1`, `FEX_X87REDUCEDPRECISION=1`),
  `xrEngine.exe` stalled pre-D3D9 (only `wine`, `libwow64fex.so`, `ntdll.so`,
  `cxcompatdb.so`, `ws2_32.so`, `win32u.so`, and `winemac.so` loaded;
  `dxmt9`/`winemetal_dxmt9.so` never loaded). `WINEDEBUG=err+all` caught the
  same `wow64.dll+0x1c2d4` (`Wow64PrepareForException`) stack overflow right
  after `winemac.drv`/`uxtheme.dll` load (`0024:err:virtual:virtual_setup_exception
  stack overflow 640 bytes addr 0x6f2f0aebc2d4`). With `FEX_DISKCACHE=0`,
  `FEX_SMCCHECKS=0` and `FEX_SMCCHECKS=2` exited immediately (`rc=1`) before
  D3D9 init, while `FEX_SMCCHECKS=full` (or heavy `WINEDEBUG=+seh` logging)
  bypassed the pre-D3D9 crash and rendered the loading screen before
  livelocking at 100% CPU (`RSS 971 MB`) in FEX `_sigtramp` (`284/785` samples)
  and `NtProtectVirtualMemory` (`81/785` samples) with `0` samples in
  `winemetal_dxmt9.so`.
- **Bundled DXVK / MoltenVK:** CrossOver Preview 20261223 bundles `DXVK`
  (`cxaddon-1.10.3-1-25-g737aacd`) and `MoltenVK` (`0.2.2018`, Vulkan
  `1.2.290`). On macOS 27.0.1, Metal shader compilation failed in smoke tests on
  both ARM64 and x86_64 (default: `cannot reserve 'texture'/'sampler' resource
  location at index 0`; `MVK_CONFIG_USE_METAL_ARGUMENT_BUFFERS=1` with and
  without `d3d9.forceSamplerTypeSpecConstants=True`: `use of undeclared
  identifier 's0_2d_shadowSmplr'`). Upstream `dxvk-v3.2.1-gplasync` failed with
  `No adapters found` (requires Vulkan 1.3), and CrossOver Preview's
  `win32u.so` hardcodes `libMoltenVK.dylib`.

## Limits

- Each value is a single observation with no measured noise band.
- Differences from the [Hadron 0.4.1 results](baselines-hadron-arm64-20261216.md)
  combine the Wine runtime, CrossOver Preview's FEX build, and newer `dxmt9`
  code.
