# Target-App D3D9 Support Audit Workflow

Use this workflow when auditing a real D3D9 title (for example 3DMark05,
3DMark06, Street Fighter IV, or S.T.A.L.K.E.R.: Call of Pripyat) against
dxmt9's actual PE, DirectWire, FFP, and Direct AIR support.

## Step 1: Preflight and owning-module inventory

1. Resolve the app's binaries from [`experiments/CATALOGUE.toml`](../../../../experiments/CATALOGUE.toml)
   and check sibling DLLs in the install directory.
2. Run `probe_pe_d3d9.py preflight --json` on the EXE and every renderer/engine
   DLL.
3. Record for each binary:
   - PE32 vs PE32+ and `imageBase`
   - High-entropy (`>= 7.2`) or packed sections (if packed, note that static
     scans on the raw disk image are incomplete; switch to runtime probes or
     unpacked renderer DLLs)
   - `d3d9.dll` / `d3dx9_*.dll` imports and static FourCC hits

## Step 2: Capability, format, and vendor-ID probe audit

Identify how the app selects its rendering path at startup:
1. Run `probe_pe_d3d9.py scan-d3d9 <binary> --min-slot 4` and locate call sites
   for `IDirect3D9::GetAdapterIdentifier` (slot 5), `CheckDeviceFormat` (slot 10),
   `CheckDeviceMultiSampleType` (slot 11), `CheckDepthStencilMatch` (slot 12),
   `GetDeviceCaps` (slot 14 / device slot 7), and `CreateDevice` (slot 16).
2. Inspect FourCC xrefs (`DF24`, `DF16`, `INTZ`, `RAWZ`, `ATOC`, `RESZ`, `NULL`,
   `NVDB`, `GET4`, `GET1`) with `probe_pe_d3d9.py xref` and `disasm` (or `rea
   decompile` when the branching logic is large).
3. Compare each probed cap/format/vendor branch against dxmt9's adapter caps and
   format table (`src/d3d9/core/`, `src/dxmt9/metal_base/`). Flag any branch
   where dxmt9's answer:
   - disables a visual effect silently,
   - advertises a feature whose runtime implementation is partial or divergent, or
   - pushes the engine onto a slower path than necessary.

## Step 3: COM method and state-constant inventory vs dxmt9

1. Run `probe_pe_d3d9.py scan-d3d9 <binary> --min-slot 16 --json` to build a
   candidate inventory of `IDirect3DDevice9` methods used by the renderer.
2. Spot-check high-risk subsystems with `disasm` on their call sites:
   - **Fixed-function pipeline (FFP)**: `SetTransform`, `SetMaterial`, `SetLight`,
     `LightEnable`, `SetTextureStageState`, `SetFVF` / `SetVertexDeclaration`
     with `SetVertexShader(NULL)` or `SetPixelShader(NULL)`.
   - **Queries & sync**: `CreateQuery` (`EVENT`, `OCCLUSION`, `TIMESTAMP*`),
     `Issue`, `GetData` polling loops.
   - **Surface & RT ops**: `StretchRect`, `UpdateSurface`, `UpdateTexture`,
     `ColorFill`, `GetRenderTargetData`, `CreateRenderTarget` MSAA, `MRT`
     (`SetRenderTarget` index > 0), `SetDepthStencilSurface(NULL)`.
   - **Draw & vertex input**: `DrawPrimitiveUP`, `DrawIndexedPrimitiveUP`,
     `ProcessVertices`, `SetStreamSourceFreq` (instancing), negative
     `BaseVertexIndex`, `StateBlock` (`Capture`/`Apply`).
3. Cross-check each confirmed method and state constant across dxmt9's three
   layers:
   - PE recorder (`src/d3d9/pe/`)
   - DirectWire state/ingress (`src/d3d9/provider/`, `src/dxmt9/metal/dxmt9_direct_encode_state.cpp`)
   - Metal 4 encoder / constants / Direct AIR / MSL (`src/dxmt9/metal/`, `src/dxmt9/shader/`)

## Step 4: Runtime cross-validation and classification

Never ship a fix or claim a gap from static disassembly alone. Cross-check every
finding against a real run of the title:
- `DXMT9_DUMP_SHADER_DIR` + `DXMT9_PERF_PSO_CACHE_DIAGNOSTICS=1` (confirms exact
  shaders, FFP keys, vertex layouts, and texture shapes actually reached)
- `DXMT9_SHADER_AIR_BACKEND=0` A/B (isolates Direct AIR vs shared state/encoder bugs)
- `dxmt9-bridge-perf-opcodes` and `result.json` (`dxmt9_perf_counters`)
- Mid-scene screenshot capture or [gputrace](../../gputrace/SKILL.md)

Classify each finding in the audit report into one of four buckets:
1. **Confirmed defect** — reproduced at runtime; fix and add a focused
   `tests/native/` CPU or Metal 4 GPU oracle regression test.
2. **Confirmed capability/path mismatch** — app takes a suboptimal or unintended
   branch due to caps/vendor/FourCC reporting; document and validate fix.
3. **Supported and verified** — static usage matches dxmt9 implementation and
   runtime evidence.
4. **Static-only / unreached** — present in binary (for example editor, debug,
   or R1/R3 fallback code) but not executed in the benchmark/game lane.
