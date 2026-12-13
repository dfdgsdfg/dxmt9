# Native ARM64 Metal Execution Paths for Wine on Apple Silicon

Reviewed: 2026-12-10.

This is an architectural, primary-source (sibling checkout `~/workspaces/dxmt`), and published-evidence study of native ARM64 Metal execution paths for Windows applications running under Wine on Apple Silicon. No local ARM64EC Wine runtime execution, out-of-process sidecar prototype, or benchmark was performed. Verified upstream/ecosystem facts and inspected codebase properties are kept separate from dxmt9 investigation candidates.

---

## 1. Why Rosetta 2 Affects Metal Userspace, Not Only dxmt9

macOS enforces single-architecture Mach-O processes: an `x86_64` process executing under Rosetta 2 cannot `dlopen` an `arm64` shared library or framework slice.

Under the current `x86_64` Wine deployment on Apple Silicon:
- **dxmt9's entire unix provider** (`winemetal_dxmt9.so`, housing `DirectMetalEncoder`, `ChunkPassDag`, shader IR translation, MSL codegen, and PSO cache management) executes as translated `x86_64` code under Rosetta 2.
- **Apple's userspace Metal runtime** loaded into that process—the `x86_64` slice of `Metal.framework` and the `AGXMetal` userspace driver bundle—also executes under Rosetta 2 translation, incurring translation overhead and x86 TSO memory-ordering constraints when encoding Metal command buffers.
- Only kernel/IOKit/AGX firmware and out-of-process Apple XPC services (such as `MTLCompilerService`) execute natively as ARM64.

Escaping Rosetta 2 on the Metal encoding path admits two fundamentally distinct architectures:
- **Path A (In-Process Native Wine):** Run Wine itself as a native `arm64` process using ARM64EC (`libarm64ecfex.dll`) and WoW64 (`libwow64fex.dll`) for x86/x64 Windows code, while linking `aarch64-unix/winemetal_dxmt9.so` directly to native `arm64` `Metal.framework` and `AGXMetal`.
- **Path B (Rosetta Wine + Out-of-Process ARM64 Sidecar):** Keep the game and `x86_64` Wine unmodified under Rosetta 2, and offload Metal encoding, `CommandQueue`, and Metal 4 calls over Mach shared-memory rings and IPC to a `posix_spawn`ed native `arm64` helper process.

---

## 2. Architecture Comparison Matrix & Diagram

| Dimension | Current Rosetta 2 In-Process (`x86_64` Wine) | Path A: Native ARM64 / ARM64EC Wine + FEX | Path B: Rosetta 2 `x86_64` Wine + ARM64 Metal Sidecar |
|---|---|---|---|
| **Game CPU execution** | Rosetta 2 (hardware TSO, OS-integrated) | FEX user-mode emulator (`libarm64ecfex.dll` / `libwow64fex.dll`) | Rosetta 2 (unchanged) |
| **PE DLL arch (`x64` / `x86`)** | `x86_64-windows` / `i386-windows` under Rosetta 2 | `aarch64-windows` (`arm64ec` for x64 callers) / `i386-windows` (WoW64) | `x86_64-windows` / `i386-windows` under Rosetta 2 |
| **Metal / AGX userspace arch** | `x86_64` under Rosetta 2 | Native `arm64` in-process | Native `arm64` in sidecar process |
| **Wine runtime requirement** | Stock `x86_64` Wine (e.g., `sikarugir-cx-24.0.7`) | ARM64EC + macOS FEX Wine runtime (e.g., Wine 11.x ARM64EC builds) | Stock `x86_64` Wine (unmodified) |
| **Presentation / WSI mechanism** | In-process `winemac.so` + `CAMetalLayer` | In-process `aarch64-unix/winemac.so` + `CAMetalLayer` | Cross-process `IOSurface` + `MTLSharedEvent` + `CALayerHost` / proxy present |
| **Post-Rosetta survival** | None | Full (eliminates Rosetta 2 dependency) | None (performance optimization while Rosetta 2 remains available) |
| **Main engineering risk** | Rosetta CPU/TSO cost on `winemetal_dxmt9.so` + `AGXMetal` | Game x86 CPU regression under FEX; macOS FEX maturity (`16 KiB` pages, `MAP_JIT`) | WSI / VSync / frame-pacing fidelity; out-of-band sync RPC and orphan cleanup |

```mermaid
flowchart LR
    subgraph PathA["Path A: In-Process ARM64EC / WoW64 Wine"]
        direction LR
        A1["Windows App\n(x64 via libarm64ecfex.dll\nor x86 via libwow64fex.dll)"] -->|"ARM64EC thunk\nor WoW64 PE boundary"| A2["PE d3d9.dll + winemetal_dxmt9.dll\n(arm64ec or i386)"]
        A2 -->|"__wine_unix_call / __wine_unix_call_wow64_funcs"| A3["Native arm64\nwinemetal_dxmt9.so"]
        A3 -->|"In-process Metal + winemac.so"| A4["Native arm64\nMetal.framework / AGXMetal / CAMetalLayer"]
    end

    subgraph PathB["Path B: Rosetta 2 Wine + ARM64 Metal Sidecar"]
        direction LR
        B1["Windows App + PE DLLs\n(x86_64 / i386 under Rosetta 2)"] -->|"POD records into\nlow-4GB shared rings"| B2["Thin x86_64\nwinemetal_dxmt9.so"]
        B2 -->|"Mach shared memory +\ncontrol RPC / doorbell"| B3["Native arm64 Sidecar\n(DirectMetalEncoder + CommandQueue)"]
        B3 -->|"Native arm64 Metal"| B4["Native arm64\nMetal.framework / AGXMetal"]
        B3 -.->|"IOSurface + MTLSharedEvent +\nCALayerHost / proxy present"| B5["Wine Cocoa Window\n(winemac.so)"]
    end
```

---

## 3. Path A Prior Art — ARM64EC Wine Accessing Metal on macOS (2025–2026)

### Mechanism

Under ARM64 Wine on macOS, the host Wine process and all `aarch64-unix/*.so` unixlibs run as native `arm64` Mach-O code and link directly against native `arm64` `Metal.framework`, `QuartzCore`, `Cocoa`, `winemac.so`, and `ntdll.so`:

1. **64-bit (`x86_64`) Windows apps:** Emulated `x86_64` game code runs under `libarm64ecfex.dll` and invokes PE DLLs compiled for `arm64ec` (`aarch64-windows` / `system32`) through ARM64EC ABI thunks. Inside those `arm64ec` PE DLLs, code executes natively as ARM64 and crosses `__wine_unix_call` straight into `aarch64-unix/*.so` (`__wine_unix_call_funcs`).
2. **32-bit (`i386` / WoW64) Windows apps (most D3D9 titles):** 32-bit PE DLLs (`i386-windows` / `syswow64`) run under `libwow64fex.dll` and transition through Wine's WoW64 unix-call thunk layer directly into the same native `arm64` unixlib (`__wine_unix_call_wow64_funcs`).

### Documented Precedents

| Project / Runtime | Verified Evidence | Metal Access Path | Limitations / Notes |
|---|---|---|---|
| **`3Shain/dxmt`** | Sibling checkout `~/workspaces/dxmt` (`HEAD` `e55ad281c60be97f8815b5848e57cfd9f967d759`, commits `db4720ea` and `7ef5d9ca`, Feb–Mar 2026) | `arm64ec` PE DLLs (`build-arm64ec.txt` using `arm64ec-w64-mingw32-gcc`/`g++`) calling native `arm64` `aarch64-unix/winemetal.so` + native `arm64` `airconv` | CI (`.github/workflows/ci.yml`, job `setup-wine-arm64ec`) targets `3Shain/wine` `wine-11.2` ARM64EC on macOS 15 |
| **CodeWeavers CrossOver Preview (ARM64 macOS)** | Published July 2026 (`20260731`+) | Upstream Wine ARM64EC + CodeWeavers macOS FEX port; graphics via **DXMT** (`arm64ec` + native `arm64` `winemetal.so`) and **MoltenVK** | Apple's proprietary `D3DMetal` (GPTK) ships `x86_64`-only and could not load natively in early ARM64 preview builds |
| **MetalSharp Wine (`Mullion` + `WineMetalGL`)** | Published project documentation (2026) | Dual-runtime shared-prefix design: ARM64EC + FEX lane routes D3D10/11/12 through `Mullion` (DXMT fork) to native Metal, DXVK/VKD3D-Proton via MoltenVK, and OpenGL via `WineMetalGL` | Retains a separate `x86_64` + Rosetta 2 lane specifically to keep Apple `D3DMetal` available; per [WineMetalGL Research Notes](winemetalgl.md) (reviewed 2026-10-17), upstream `WineMetalGL` release `3.2.0` officially supported `x86_64` Wine 11.x |
| **Upstream Wine (`winemac.drv` + `winevulkan` + `MoltenVK`)** | Wine 10.0+ ARM64EC, Wine 11.x macOS updates | Native `aarch64-unix/winemac.so` (including `CALayerHost`-based `WineMetalViewSwapChain`) + `aarch64-unix/winevulkan.so` linking native `arm64` `libMoltenVK.dylib` | Provides native ARM64 Vulkan-over-Metal without any custom bridge, though D3D translation still depends on DXVK/VKD3D or a direct Metal backend |

Primary-source findings from `~/workspaces/dxmt` (`db4720ea` and `7ef5d9ca`):
- Commit `7ef5d9ca` (`build: add arm64ec support`) required only 6 files (`+34/-10`): a `build-arm64ec.txt` cross-file (`cpu_family = 'aarch64'`, `arm64ec-w64-mingw32-*`), `native_compiler_arch = 'arm64'` in `meson.build`, `aarch64-windows` / `aarch64-unix` install directories, and enabling darwin `airconv` / `winemetal/unix` builds when `cpu_family == 'aarch64'`.
- **Critical `arm64ec` preprocessor pitfall (`db4720ea` in `src/util/util_bit.hpp`):** `arm64ec` compilers define **both** `__x86_64__` / `_M_X64` (for x86-compatible source portability) and `__arm64ec__` / `_M_ARM64EC`. Any `#if defined(__x86_64__)` guard protecting x86 intrinsics or `_mm_pause()` / `__builtin_ia32_pause()` must explicitly write `defined(__x86_64__) && !defined(__arm64ec__)` (and similarly negate `_M_ARM64EC` for `_M_X64`).
- In `src/winemetal/unix/winemetal_unix.c` (`_MTLSharedEvent_setWin32EventAtValue`), the unixlib spins with `__asm__ __volatile__("yield")` under `__aarch64__` while `src/winemetal/wineunixlib.h` carries the `__aarch64__` `__wine_jmp_buf` ABI layout.

### macOS Constraints for Path A

- **Potential x86 game CPU regression:** Rosetta 2 leverages Apple Silicon hardware x86 TSO memory-ordering support and OS-level ahead-of-time/JIT integration. In CPU-bound x86/x64 D3D9 games (such as S.T.A.L.K.E.R.: Call of Pripyat), FEX can lag Rosetta 2 on game-thread CPU performance.
- **macOS FEX maturity:** FEX on macOS faces `16 KiB` page-size emulation and `MAP_JIT` / code-signing constraints that remain less mature than Linux ARM64 FEX.
- **Current dxmt9 runtime qualification:** As documented in [wild-run rules](../../agents/rules/test_wild.rules.md), dxmt9 currently qualifies against `sikarugir-cx-24.0.7` (`x86_64` Wine with symbol-exposing `winemac.so`).

---

## 4. Path B Prior Art — Rosetta 2 x86_64 Wine + Out-of-Process ARM64 Metal Sidecar

### Decoupling from Path A Constraints

Path B is **completely orthogonal** to the ARM64EC + FEX tradeoffs:
- The Windows application, `d3d9.dll`, `winemetal_dxmt9.dll`, and Wine (`sikarugir-cx-24.0.7` or CrossOver) continue running **unmodified** as `x86_64` under Rosetta 2, preserving Rosetta 2 game-engine CPU performance and WoW64 compatibility.
- Only a companion macOS binary spawned via `posix_spawn` (native `arm64`) runs outside the Wine process, driving `DirectMetalEncoder`, `ChunkPassDag`, `CommandQueue`, shader compilation, and `Metal.framework` / `AGXMetal` natively on ARM64.

No mainstream Wine D3D translator (`D3DMetal`, `CrossOver`, `DXMT`, or `MoltenVK`) ships this out-of-process sidecar layout as its primary architecture—mainly because conventional translators hold raw Metal pointers or synchronous callbacks on app threads (making process splitting expensive), Rosetta's bottleneck often sits in game CPU or GPU work rather than Metal encoding, and long-term post-Rosetta planning favors ARM64EC. However, every IPC, shared-ring, and presentation primitive required for Path B is battle-tested in production macOS graphics and cross-architecture systems.

### Verified Cross-Process & Cross-Architecture Precedents

| System / Pattern | Process / VM Boundary | Transport & Sync | Cross-Process Presentation | Relevance to dxmt9 Path B |
|---|---|---|---|---|
| **`steamac` (`wmtr` / `libwmtr_host.dylib`)** | Guest VM (`libkrun` Linux/Wine + DXMT) ↔ native `arm64` macOS host | Serialized DXMT `winemetal` command stream over shared memory (`virtio-gpu`) | Host-side Metal rendering directly to `CAMetalLayer` | Proves DXMT's `winemetal` boundary itself can be remoted to a native `arm64` macOS Metal host |
| **`virtio-gpu Venus` (`krunkit` + `virglrenderer`), Android `gfxstream` ASG, Parallels / VMware** | Guest OS ↔ native `arm64` host renderer | Shared-memory command rings + pooled shmem blobs + conditional doorbell; see [Shared-Ring Flat Opcode Stream Prior Art](shared-ring-flat-opcode-stream.md) | Host Metal/Vulkan scanout / `IOSurface` composition | Isomorphic ring, doorbell-elision, and copy-once TOCTOU validation pattern |
| **Chromium GPU Process (ANGLE/Dawn→Metal) & WebKit `GPUProcess`** | Renderer process ↔ isolated Metal GPU process | Mach shared-memory command buffer + `TransferBuffer` segments | Zero-copy `IOSurface` (`IOSurfaceLookup`) + `CAContext` / `CALayerHost` remote layer composition | Canonical macOS template for decoupled Metal encoding + window server composition |
| **Upstream Wine `winemac.drv` (`WineMetalViewSwapChain`)** | Separate rendering process ↔ Wine Cocoa window process | Cross-process layer binding | `CALayerHost` inside Wine's Cocoa window view hierarchy | Validates that Wine `winemac` windows can display Metal swapchains owned by another process |
| **Apple `AUHostingService` & UTM/QEMU `QEMURenderServer`** | `arm64` host ↔ `x86_64` Rosetta plugin (or emulator ↔ Metal server) | Shared-memory lock-free rings + Mach ports / XPC + `IOSurface` | `IOSurface` texture handoff | Apple-sanctioned macOS production pattern for crossing the `x86_64` ↔ `arm64` process divide |

### Engineering Constraints Specific to dxmt9 Path B

1. **WSI / Present Boundary (`src/dxmt9/present/dxmt9_presenter_macdrv.mm`, `src/dxmt9/present/dxmt9_presenter.mm`):**
   - `Presenter` (`Presenter::acquireDrawable`, `Presenter::encodeCommands`, `Presenter::encodeCommandsMetal4`) currently acquires and presents `CAMetalDrawable` instances directly from `winemac.so`'s `CAMetalLayer` (`borrowLayerForHwnd` / `acquireLegacyLayerForHwnd`).
   - `CAMetalLayer` and `CAMetalDrawable` cannot cross process boundaries. A sidecar design must render final frames into `IOSurface`-backed `MTLTexture`s, synchronize GPU completion via `MTLSharedEvent` (exported over Mach port), and present into the Wine window via either `CALayerHost` / `CAContext` or a lightweight Wine-side `CAMetalLayer` proxy blit—re-qualifying Direct-to-Display, VSync, and frame-pacing behavior.
2. **Out-of-Band Synchronous Calls & WoW64 4 GiB VA Budget:**
   - While draw/state packets fit the existing shared rings, resource creation/destruction, oversized `Lock`/`Unlock` transfers, and synchronous readbacks (`GetRenderTargetData`) must run over a control RPC + bounded shared transfer slabs.
   - Under 32-bit WoW64 games, the Wine PE side still faces a 4 GiB virtual address limit; shared rings/slabs must remain bounded in low-4 GiB space on the Wine side, whereas the 64-bit `arm64` sidecar can map those memory entries at arbitrary virtual addresses and address payloads by offset.
3. **IPC Wakeup Latency & Lifecycle / Orphan Cleanup:**
   - Asynchronous command batches amortize Mach/pipe wakeup latency, but synchronous readbacks and blocking queries require adaptive spin + doorbell wake.
   - The sidecar must monitor Wine process death (e.g., `DISPATCH_SOURCE_TYPE_PROC`, Mach port dead-name notification, or pipe EOF) so a game crash never leaks an orphaned Metal encoder process or pinned `IOSurface`s.
4. **Strategic Scope:**
   - Path B is a **performance optimization** while Rosetta 2 remains supported on macOS; unlike Path A, it does **not** solve future Rosetta 2 deprecation.

---

## 5. dxmt9 Codebase Readiness & Measurement Gate

### Path A (ARM64EC Wine) Readiness

**Already wired in `dxmt9`:**
- **Unix module build (`src/winemetal/unix/meson.build`):** `dxmt9_winemetal_unix_runtime_subdir` already maps `-arch arm64` to `aarch64-unix` and links `winemac.so`, `ntdll.so`, `AppKit`, `Foundation`, `Metal`, and `QuartzCore`.
- **PE bridge build (`src/winemetal/meson.build`):** `winemetal_runtime_subdir` already handles non-`x86`/`x86_64` `host_machine.cpu_family()` values (`aarch64-windows`).
- **Pointer-free dual dispatch tables (`src/winemetal/unix/winemetal_unix.cpp`, `src/winemetal/winemetal_thunks.hpp`):** `Dxmt9WinemetalAbiHashParams`, `Dxmt9WinemetalCompileShaderParams`, `__wine_unix_call_funcs`, and `__wine_unix_call_wow64_funcs` already enforce pointer-free POD thunk layouts for both 64-bit and 32-bit WoW64 callers.

**Concrete gaps before an ARM64EC build/run:**
- **Cross-file missing:** `cross/aarch64-windows.ini` targets `aarch64-w64-mingw32-clang`, not `arm64ec-w64-mingw32-*`; an ARM64EC cross-file (and Meson `src/d3d9/` / `src/win32/` `arm64ec` flag verification) is not yet present.
- **`arm64ec` pause-intrinsic bug hazard (`src/d3d9/pe/d3d9_pe_device_recorder.cpp`):** Inside `D3D9DeviceImpl::TryAcquireStagedDynamicForChild`, the spin-wait loop around `tryAllocSharedUploadRingAt` uses `#if defined(__x86_64__) || defined(__i386__)` to emit `__builtin_ia32_pause()`. Under an `arm64ec` compiler (which defines `__x86_64__` alongside `__arm64ec__`), that guard would compile x86 pause instructions on an ARM64EC target unless updated to `(defined(__x86_64__) && !defined(__arm64ec__)) || defined(__i386__)` with an ARM64 `__asm__ __volatile__("yield")` branch.
- **Runtime qualification gap:** [test_wild.rules.md](../../agents/rules/test_wild.rules.md) has no qualified ARM64EC+FEX Wine runtime entry yet.

### Path B (ARM64 Sidecar) Readiness & Mandatory ROI Gate

**Already wired in `dxmt9`:**
- Pointer-free shared-memory ring headers and progress page (`D9CSharedQueueProgress`, `D9CSharedQuerySlot`, `D9CSharedUploadRingHeader`, `D9CSharedCommandRingHeader` in `include/dxmt9/device_c.h`) and async encode queue separation (`DirectEncodeQueue` in `src/dxmt9/metal/dxmt9_direct_encode_queue.hpp`).

**Mandatory measurement gate before prototyping Path B:**
- Capture `xctrace` Time Profiler traces per [trace_xctrace.rules.md](../../agents/rules/trace_xctrace.rules.md) and [trace_instruments.rules.md](../../agents/rules/trace_instruments.rules.md) on representative wild workloads (3DMark05 GT1, S.T.A.L.K.E.R.: Call of Pripyat, Street Fighter IV).
- Measure the actual fraction of frame time where the `directEncodeThread_` and Rosetta-translated `Metal.framework` / `AGXMetal` userspace code sit on the critical path compared to game CPU execution and GPU execution. Only build a cross-process sidecar if encoding/driver Rosetta overhead is a verified critical-path bottleneck (or once shared-ring zero-copy transport from [Shared-Ring Flat Opcode Stream Prior Art](shared-ring-flat-opcode-stream.md) is already in place).

---

## Related Documents

- [Shared-Ring Flat Opcode Stream Prior Art](shared-ring-flat-opcode-stream.md) — shared-memory ring, conditional doorbell elision, and TOCTOU validation patterns directly reusable for both in-process `SharedRingV1` and any future out-of-process sidecar.
- [DXMT Architecture Research Notes](dxmt.md) — upstream `3Shain/dxmt` module and `winemetal` design baseline.
- [WineMetalGL Research Notes](winemetalgl.md) — comparative Wine/Metal unix-bridge and `winemac` window-integration notes.
- [Wild-Run Wine Rules](../../agents/rules/test_wild.rules.md) — currently qualified Wine runtimes (`sikarugir-cx-24.0.7`) and `winemac.so` symbol requirements.
