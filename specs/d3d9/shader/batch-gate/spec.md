---
type: "Spec"
title: "Real-World D3DBC Batch Verification Gate & Synthetic-Input GPU Diff Spec"
description: "Offline native batch gate over locally cached D3DBC dumps with static AIR/Metal validation, synthetic-input MSL-vs-AIR GPU pixel differential oracle, and AGX disassembly audit."
tags: [specs, d3d9, shader, ir, air, verification, spec]
---

# Real-World D3DBC Batch Verification Gate & Synthetic-Input GPU Diff Spec

This document specifies an offline native verification gate
(`dxmt9-shader-air-batch-gate`) over locally cached real-world D3D9 shader
bytecode (`.bin`) dumps, implementing `R-CORE-SHADER-12.1` through
`R-CORE-SHADER-12.9` in [requirements.md](../requirements.md). It extends
[ir-air/spec.md](../ir-air/spec.md) to bridge isolated synthetic tests (`dxmt9-shader-air-diff-spec`,
`dxmt9-shader-corpus-air-diff`) and wild Wine benchmark runs (3DMark05/06, SFIV).

---

## 1. Architecture & Four-Stage Pipeline

```mermaid
flowchart LR
    APP["One-Time App Run (Wine)\nDXMT9_DUMP_SHADER_BYTECODE_DIR"] -->|"writes *.bin + *.txt"| CACHE["Local Gitignored Bundle\n(experiments/shader-dumps/<id>/\n+ MANIFEST.toml)"]
    CACHE --> S1["Stage 1: Ingest & Deduplicate\nDecode -> SSA Lower -> verifyIr\n-> Dual-ABI AIR Emit"]
    S1 -->|"emit.ok == false"| HIST["Fallback Histogram\n(normalized reason + hashes)"]
    S1 -->|"emit.ok == true"| S2["Stage 2: MTLDevice Load\nnewLibraryWithData: +\nEntry Function Lookup"]
    S2 --> S3["Stage 3: Synthetic-Input Oracle\nMSL vs AIR GPU Pixel Diff (PS/VS)\n+ VS Software VM Check"]
    S3 -->|"--agx-audit"| S4["Stage 4: applegpu AGX Audit\nArchive Extract + G13 Disasm\n(stack_ops, todo_ops, insns)"]
    S2 --> RPT["dxmt9.d3dbc_batch_gate_report.v1\n(stdout summary + JSON)"]
    HIST --> RPT
    S3 --> RPT
    S4 --> RPT
```

| Stage / Artifact | Owner | Purpose | Wine Required |
|---|---|---|---|
| D3DBC Capture (`*.bin`) | `src/d3d9/provider/device_c_shader_dump.cpp` (`DXMT9_DUMP_SHADER_BYTECODE_DIR`) | One-time capture of raw `uint32_t` D3DBC token streams (`<label>-<hash>.bin`) | Yes (once per game/build) |
| Batch Runner (`dxmt9-shader-air-batch-gate`) | `tests/native/shader/` (LGPL-2.1-or-later host binary) | Recursive `.bin` scan, SSA IR/AIR emit, live Metal load, synthetic GPU pixel diff, AGX batch audit | No (~1-15s native) |
| Self-Test (`dxmt9-shader-air-batch-gate-selftest`) | `tests/native/shader/` | Clean-room Meson CI target generating temporary synthetic `.bin` dumps (pass + injected failure cases) | No |

---

## 2. Ownership, Cache Convention & Provenance Boundary

1. **Producer (`DXMT9_DUMP_SHADER_BYTECODE_DIR`)**:
   `maybeDumpShaderBytecode()` in `src/d3d9/provider/device_c_shader_dump.cpp` writes raw
   binary D3DBC DWORD streams as `<label>-<hash>.bin` alongside human-readable
   hex dumps (`<label>-<hash>.txt`). Existing probe tooling
   (`scripts/perf/run_3dmark05_perf_probe.sh`) already supports setting this
   directory during capture runs.
2. **Local Cache Locations & Required Per-Bundle Provenance (`MANIFEST.toml`)**:
   Dumped third-party shader binaries live in gitignored local bundles:
   - Canonical workspace location: `experiments/shader-dumps/<bundle-id>/`
     (gitignored by `experiments/shader-dumps/*` while keeping only
     `experiments/shader-dumps/README.md` tracked, mirroring `experiments/wine/`
     and `experiments/render-tapes/`).
   - Optional external override: `$DXMT9_D3DBC_CACHE_DIR` (or
     `~/.cache/dxmt9/d3dbc-corpus/<bundle-id>/`, e.g. on an external drive).

   Each bundle directory must include a gitignored `MANIFEST.toml` matching
   `schema = "dxmt9.d3dbc_dump_manifest.v1"` (`manifest_version = 1`):

   ```toml
   manifest_version = 1
   schema = "dxmt9.d3dbc_dump_manifest.v1"

   [provenance]
   bundle_id = "3dmark05-gt1"
   app_id = "app-d3d9-3dmark05"          # matching experiments/CATALOGUE.toml
   scene = "gt1"
   source_kind = "local-capture"          # or "synthetic-selftest"
   license_scope = "local-only-third-party"
   captured_at = "2026-12-10T11:30:00Z"  # RFC 3339 UTC
   dxmt9_git_sha = "60435da4"
   wine_id = "sikarugir-cx-24.0.7"
   capture_command = "..."
   notes = ""

   [summary]
   bin_count = 142
   unique_hash_count = 142
   content_sha256 = "<optional sha256 over sorted (relpath, sha256)>"
   ```

   `dxmt9-shader-air-batch-gate` validates this provenance manifest by default
   before scanning `*.bin` payloads (failing closed if missing or malformed,
   unless `--allow-unmanifested` is passed for ad-hoc scratch directories), and
   supports `--write-manifest` to stamp `MANIFEST.toml` right after capture.
3. **License & Provenance Isolation**:
   Third-party application shader dumps (`.bin`, `.txt`, per-bundle
   `MANIFEST.toml`, and derived screenshots or Metal archives) must never be
   committed or force-added to git or stored under `tests/shader_runner/corpus/`.
   Only LGPL-2.1-or-later clean-room harness source code, `experiments/shader-dumps/README.md`,
   wrapper scripts, and the self-test fixture generator belong in source control.
   Failures discovered against local dumps must be reduced to minimal,
   clean-room D3DBC unit or `.shader_test` fixtures before committing fixes.

---

## 3. Stage 1 — Ingestion, Deduplication & Dual-ABI AIR Emit

For a configured root directory (`--dir <path>`):

0. **Provenance Check**:
   - Unless `--allow-unmanifested` is specified, verify `<dir>/MANIFEST.toml`
     exists, declares `schema = "dxmt9.d3dbc_dump_manifest.v1"`, and provides
     non-empty `[provenance]` fields (`bundle_id`, `app_id`, `source_kind`,
     `license_scope`, `captured_at`, `dxmt9_git_sha`). Missing or malformed
     provenance fails Stage 1 closed unless `--allow-unmanifested` is set.

1. **Deterministic Discovery & Structural Bounds**:
   - Recursively enumerate `*.bin` files and sort paths lexicographically for
     reproducible ordering.
   - Read each file into raw bytes and verify:
     - non-empty and `byteSize % 4 == 0`;
     - word count `<= 65536` (`kMaxShaderDwords` matching `device_c_shader_dump.cpp`);
     - first DWORD is a valid D3DBC version token (`(ver >> 16) == 0xfffe` for
       vertex shaders, `0xffff` for pixel shaders).
   - Malformed `.bin` files (truncated DWORDs, invalid header) increment
     `ingest_invalid` and log a warning without aborting unrelated shaders unless
     `--strict-ingest` is set.
2. **Content Deduplication & Filtering**:
   - Compute FNV-1a 64-bit bytecode hash and deduplicate identical byte payloads
     captured across multiple benchmark scenes or subdirectories (recording first
     seen relative path and alias count).
   - Support optional `--filter-hash <hex_or_dec>`, `--limit <N>`, and
     `--shard <k>/<m>` (hash-modulo sharding for parallel batch execution).
3. **Dual-ABI Lowering & Fail-Closed Guarantee**:
   For each unique shader:
   - Decode via `dxmt9::translator::test::decodeD3DBytecodeForTest(ref, isVertex, DrawDesc{})`.
     If `decoded.instructions.empty()`, record under `decode_failed` and stop
     for that shader.
   - Lower & verify SSA IR: `lowerD3dbcToSsaIr(decoded)` → `optimizeSsaIr(ir)` →
     `verifyIr(ir)`.
   - Attempt AIR emission for both `AirAbiMode::Standalone` and
     `AirAbiMode::RuntimeDirect`.
   - **Fail-closed contract**: whenever `!verifyIr(ir).ok` or `!emit.ok`,
     `metallibBytes` must be empty. Any non-empty buffer on failure is a hard
     gate failure (`fail_closed_violations`).
   - Normalize fallback/verify errors into `fallback_histogram` (sorted by
     count descending, storing sample hashes and models such as `ps_2_0`,
     `ps_3_0`, `vs_2_0`, `vs_3_0`) so unsupported opcode and control-flow
     priorities are directly observable.
   - When `--min-air-coverage-pct <pct>` (default `0.0`) is specified, exit
     non-zero if `100.0 * air_emitted / decoded_shaders < pct`.

---

## 4. Stage 2 — Live `MTLDevice` Load & Entry Reflection

For every shader where Stage 1 emitted both `Standalone` and `RuntimeDirect`
`.metallib` payloads:

1. Load both byte buffers on `MTLCreateSystemDefaultDevice()` via
   `newLibraryWithData:error:`.
2. Resolve the expected entry function for each ABI:
   - `Standalone`: `vertexMain` / `fragmentMain`
   - `RuntimeDirect`: `dxmt9_vs` / `dxmt9_fs`
3. Check `functionType` matches shader stage (`MTLFunctionTypeVertex` or
   `MTLFunctionTypeFragment`).
4. Any `nil` library, missing entry function, or wrong function type increments
   `air_load_mismatch` (hard gate failure, non-zero exit).

---

## 5. Stage 3 — Synthetic-Input Offscreen GPU Pixel Differential Oracle

Static `.metallib` loading proves Metal bitcode/ABI validity, not arithmetic or
control-flow correctness. Because raw `.bin` dumps lack partner shaders and
runtime draw state, Stage 3 constructs deterministic self-contained render passes
comparing **MSL** (`emitSsaIrToMsl()` via `newLibraryWithSource:`) as oracle
against **AIR** (`emitSsaIrToMetallib()` via `newLibraryWithData:`) as subject.

Stage 3 executes both `Standalone` ABI (primary semantic parity gate) and, when
`--verify-runtime-direct-pso` is enabled, `RuntimeDirect` constant-buffer ABI
wiring. Tests run on an offscreen `16x16` grid (no windowing or Wine).

### 5.1 Standalone Pixel Shader (`ps_2_0` / `ps_2_x` / `ps_3_0`) Harness

1. **Synthesized Companion Vertex Shader**:
   Generated programmatically in MSL from `IrModule::inputs`:
   - Emits a two-triangle (`6`-vertex) or two-quad (`12`-vertex) mesh covering
     NDC `[-1, 1] x [-1, 1]`:
     - First triangle/quad uses **CCW** winding (`front_facing == true` for
       `VFace` `+1` coverage).
     - Second triangle/quad uses **CW** winding (`front_facing == false` for
       `VFace` `-1` coverage), rendered with `MTLCullModeNone`.
   - Outputs smooth, spatially varying `position` (`VPos`), `color`,
     `secondaryColor`, `texcoord0..7`, and `fogFactor` gradients derived from
     screen coordinates `(u, v) in [0, 1]^2` so screen-space derivatives
     (`dsx`/`dsy`), branch conditions, and `TEXKILL` vary across pixels rather
     than collapsing to uniform constants.
2. **Shared Procedural Mipmapped Texture Pool**:
   Allocated once per batch run on `MTLDevice` and reused across all draws:
   - `Texture2D`: `32x32`, `MTLPixelFormatRGBA8Unorm`, 6 mip levels with distinct
     continuous gradients + per-mip bias/LOD modulation so `Plain`, `Project`,
     `Bias`, `Lod`, and `Grad` sampling produce measurably distinct outputs.
   - `TextureCube`: `16x16` per face (`6` slices), mipmapped, distinct per-face
     and per-direction signatures.
   - `Texture3D`: `16x16x16`, mipmapped, distinct `(u, v, w)` slice gradients.
   Bound to all declared `IrModule::samplers` (slots `0..15`) with linear + mip
   linear + repeat wrap `MTLSamplerState`.
3. **Deterministic Multi-Seed Constants (`--synth-seeds`, default `2`)**:
   Constant buffers (`float c[256]`, `int i[16]`, `bool b[16]`) are keyed
   deterministically by `(shaderHash, seedIndex)` (splitmix64 PRNG):
   - **Seed 0 (Well-Conditioned Domain)**: small bounded finite floats whose
     components stay safely away from zero divisors and extreme exponents
     (e.g., `c[j].xyz` in `[0.25, 1.5]` or signed unit vectors, `c[j].w` in
     `[0.5, 2.0]`), paired with alternating `bool` masks.
   - **Seed 1+ (Signed / Branch / Kill Stress)**: wider signed values in
     `[-2.0, 2.0]` (including negative inputs for `CMP`/`SLT`/`SGE`/`TEXKILL`
     and non-unit `.w` for `TEXLDP` projection) plus inverted `bool` masks to
     exercise alternate `IF/ELSE` control-flow arms.
4. **Render Targets, Sentinel Clear & Attachment Allocation**:
   - Color attachments `MRT0..MRT(k-1)` (`k = maxColorOutputIndex + 1`, `1..4`)
     use `MTLPixelFormatRGBA16Float` (or `RGBA8Unorm` with `--rgba8-oracle`),
     cleared before each draw to a finite non-trivial sentinel
     `(-7.25f, 13.5f, -3.75f, 0.125f)`. Comparing against the sentinel after
     rendering cleanly identifies discarded (`TEXKILL` / `discard_fragment`) vs
     written pixels without ambiguity.
   - When `OutputSemantic::Depth` (`oDepth`) is declared, attach
     `MTLPixelFormatDepth32Float` cleared to `1.0f` with
     `MTLCompareFunctionAlways` and `depthWriteEnabled = YES`, and read back
     depth alongside color MRTs.
5. **Pixel Diff & Non-Finite Classification Policy**:
   For each pixel `(x, y)` and each active attachment across MSL vs AIR:
   - **Write/Discard Mask Parity**: `isWritten(msl) == isWritten(air)` must hold
     for every pixel. Any mismatch (`discard_mismatch`) is a hard failure.
   - **Finite Tolerance**: when both MSL and AIR values are finite on a written
     pixel:
     - `RGBA16Float`: `|msl - air| <= max(absTol, relTol * max(|msl|, |air|))`
       with default `absTol = 2.0e-3f`, `relTol = 2.0e-3f` (`absTol` / `relTol`
       configurable via CLI).
     - `RGBA8Unorm` (optional): `<= 1 LSB` (`1/255`).
     - `Depth32Float`: `|msl_d - air_d| <= 1.0e-4f` on written pixels; exact
       clear value `1.0f` on discarded pixels.
   - **Non-Finite Policy (`NaN` / `Inf`)**:
     Real-world shaders fed arbitrary constants may legitimately evaluate
     `0 * inf`, `rsqrt(<= 0)`, or `log(<= 0)` on some seeds:
     - If **both** MSL and AIR produce `NaN` or same-signed `Inf` for a channel,
       classify as `both_nonfinite` (recorded in telemetry; non-fatal).
     - If **only one** backend produces `NaN`/`Inf` while the other is finite,
       or if `Inf` signs differ, classify as `one_sided_nonfinite` (hard
       failure).
   - **Vacuous Coverage Tracking**:
     Record `all_discarded_both` in telemetry when every seed produces 0 written
     pixels identically on both MSL and AIR (so vacuous kills remain visible
     without hiding real failures).

### 5.2 Standalone Vertex Shader (`vs_2_0` / `vs_3_0`) Harness

Feeding unconditioned random constants to a real-world vertex shader almost
always produces invalid clip coordinates (`w <= 0` or `|x| > |w|`), causing the
rasterizer to clip all triangles and turn GPU pixel comparison into a vacuous
no-op. Stage 3 avoids this with a two-part VS oracle:

1. **Conditioned-MVP Rasterized MRT-Fold GPU Pass**:
   - **Input Stream**: A regular `4x4` triangle grid (`96` vertices / `32`
     triangles) covering NDC `[-0.95, 0.95]^2` with smooth non-zero `NORMAL`,
     `COLOR`, `BLENDWEIGHT`/`BLENDINDICES` (valid in-bounds bone indices `0..3`),
     and `TEXCOORD0..7`.
   - **Conditioned Constants (Seed 0)**: Populate 4x4 aligned `float4`
     constant blocks with near-identity / mild-scale affine transforms
     (e.g. `diag(0.85, 0.85, 0.5, 1.0)` with small translation `z = 0.25`) so
     standard `m4x4` / `dp4` world-view-projection chains keep `clip.w ~ 1.0`
     and land inside the frustum. Seed 1+ varies perturbation matrices and
     skinning/branch constants. If Seed 0 yields `0` rasterized pixels on both
     backends, retry up to `3` fallback constant patterns (identity + unit
     constants, unit scale + zero offset).
   - **Companion Capture Fragment Shader**: Synthesized from the VS
     `IrModule::outputs` layout. Folds every declared `VSOut` field
     (`position.z/w`, `color`, `secondaryColor`, `texcoord0..7`, `fogFactor`,
     `pointSize`) across up to `4` `RGBA16Float` MRTs using distinct linearly
     independent channel combinations so a divergence in *any* varying is
     guaranteed to change at least one MRT pixel.
   - **Clip-Coverage & Pixel Parity**:
     - Rasterized coverage masks between MSL and AIR must match (`clip_mismatch`
       is a hard failure).
     - If all fallback seeds clip to `0` pixels identically on both backends
       (e.g., complex shadow/projection math assuming app-specific bone or
       viewport uniforms), mark the draw `gpu_diff_vacuous_clipped` in telemetry
       rather than counting it as a non-vacuous GPU pass.
2. **Mandatory Software-VM Cross-Check**:
   Every VS (regardless of raster clipping) also executes on the deterministic
   `dxmt9::ir` software VM vs the legacy D3DBC VM across synthetic vertex records
   and constants, checking all `oPos`, `oColor`, `oTexcoord*`, `oFog`, and
   `oPts` outputs directly (pre-opt vs D3DBC VM and post-opt vs pre-opt). Any
   semantic discrepancy (`vm_mismatch`) fails Stage 3 even if the shader clipped
   in rasterization.

---

## 6. Stage 4 — Optional Batch `applegpu` AGX Disassembly Audit

When invoked with `--agx-audit` (bounded by `--agx-limit <N>`, default `32`, or
`--agx-all` for full corpus sweeps):

1. Compiles paired MSL (`vertexMain`/`fragmentMain`) and AIR (`vertexMain`/`fragmentMain`
   from `Standalone`, plus `RuntimeDirect` when `--agx-runtime-direct` is set)
   into `MTLBinaryArchive` files via `dxmt9-agx-archive-compile` (passing
   `--vertex` / `--fragment`, and `--with-depth` automatically whenever
   `OutputSemantic::Depth` is present).
2. Extracts Mach-O / GPU binaries via `dxmt9-applegpu-archive-extractor` and
   disassembles via `subprojects/applegpu/disassemble.py`.
3. Enforces per-shader invariants:
   - `air.stack_ops <= msl.stack_ops` (specifically failing if `msl.stack_ops == 0`
     and `air.stack_ops > 0`, flagging unexpected scratch spilling).
   - `air.todo_ops <= msl.todo_ops`.
   - `air.sample_mask > 0` whenever `msl.sample_mask > 0`, and `air.zs_emit > 0`
     whenever `msl.zs_emit > 0`.
4. Aggregates instruction-count ratio (`air.insns / max(msl.insns, 1)`) p50, p95,
   and max in the JSON report to detect code-bloat regressions (such as redundant
   branch materialization or excessive unrolled constant loads).

---

## 7. CLI Contract, JSON Report Schema & Performance Budgets

### 7.1 CLI Flags

| Flag | Default | Meaning |
|---|---|---|
| `--dir <path>` | required | Root directory containing cached `*.bin` D3DBC dumps |
| `--report-json <path>` | none | Output path for `dxmt9.d3dbc_batch_gate_report.v1` JSON |
| `--synth-seeds <N>` | `2` | Constant-buffer seed count for Stage 3 GPU differential checks |
| `--skip-gpu-diff` | off | Run Stages 1–2 only (fast compile/load/fallback triage loop) |
| `--rgba8-oracle` | off | Also run Stage 3 against `RGBA8Unorm` (`<= 1 LSB`) targets |
| `--abs-tol <f>` / `--rel-tol <f>` | `2e-3` / `2e-3` | `RGBA16Float` pixel comparison tolerances |
| `--min-air-coverage-pct <pct>` | `0.0` | Minimum percentage of decoded shaders required to emit AIR cleanly |
| `--allow-unmanifested` | off | Permit scratch directories without a `MANIFEST.toml` provenance file |
| `--write-manifest` | off | Stamp/update `<dir>/MANIFEST.toml` (`dxmt9.d3dbc_dump_manifest.v1`) using `--bundle-id`/`--app-id`/`--scene`/`--wine-id` and scanned `.bin` summary |
| `--agx-audit` | off | Enable Stage 4 `applegpu` AGX disassembly audit |
| `--agx-limit <N>` | `32` | Max shaders audited in Stage 4 (overridden by `--agx-all`) |
| `--certify-air <path>` | unset | Certify every emitted `Standalone` and `RuntimeDirect` shader trace via the Lean 4 `dxmt9-shader-air-validator` executable; fails non-zero on any `REJECT` |
| `--filter-hash <h>` / `--limit <N>` / `--shard <k>/<m>` | unset | Subset selection and sharding |

### 7.2 JSON Report Schema (`dxmt9.d3dbc_batch_gate_report.v1`)

The report JSON must emit deterministic key ordering containing:

- `schema`: `"dxmt9.d3dbc_batch_gate_report.v1"`
- `bundle_provenance`: `{ manifested, bundle_id, app_id, scene, source_kind, license_scope, captured_at, dxmt9_git_sha }`
- `input_dir`, `total_bin_files`, `unique_shaders`, `ingest_invalid`, `decode_failed`
- `stage_counts`: `{ vs_2_0, vs_3_0, ps_2_0, ps_2_x, ps_3_0, other }`
- `ssa_verified`, `air_emitted`, `air_load_mismatch`, `fail_closed_violations`
- `fallback_histogram`: array of `{ reason, count, sample_hashes: [...] }` sorted by `count` desc
- `gpu_diff`: `{ attempted, non_vacuous_passed, all_discarded_both, vs_vacuous_clipped, both_nonfinite_events, vm_checked, mismatches_count }`
- `agx_audit`: `{ audited, pass, stack_regressions, todo_regressions, mask_or_zs_regressions, insn_ratio_p50, insn_ratio_p95, insn_ratio_max }`
- `air_certify`: `{ enabled, attempted, valid, rejected }`
- `mismatches`: capped list of structured failure records (`{ file, hash, stage, model, seed, kind, x, y, attachment, msl_rgba, air_rgba, max_delta }`)

### 7.3 Performance Targets & Memory Discipline

- **Stage 1 + Stage 2**: `< 2.0s` per 500 unique shaders on Apple Silicon.
- **Stage 3 (2 seeds)**: `< 15.0s` per 500 unique shaders by sharing one
  `MTLDevice`, one `MTLCommandQueue`, pre-allocated procedural textures, and
  reusable `MTLRenderPipelineState` / offscreen render targets across draws.

---

## 8. Verification Mapping & CI Self-Test

| Requirement | Verification Target | Evidence |
|---|---|---|
| `R-CORE-SHADER-12.1` | `dxmt9-shader-air-batch-gate-selftest` | Deterministic `*.bin` scan, bounds checks, and hash deduplication over temp dir |
| `R-CORE-SHADER-12.2` | `dxmt9-shader-air-batch-gate-selftest` | Zero third-party `.bin` files in tracked repo; clean-room temporary dump generation |
| `R-CORE-SHADER-12.3` | `dxmt9-shader-air-batch-gate-selftest` | Fail-closed AIR emit on unsupported ops + ranked `fallback_histogram` + `air_load_mismatch == 0` |
| `R-CORE-SHADER-12.4` | `dxmt9-shader-air-batch-gate-selftest` | Synthetic-input PS GPU diff across gradients, `VFace` (`CW`/`CCW`), 2D/Cube/3D textures, `MRT`, and `oDepth` |
| `R-CORE-SHADER-12.5` | `dxmt9-shader-air-batch-gate-selftest` | Two-part VS oracle: conditioned-MVP MRT-fold GPU pass + software VM cross-check + explicit vacuous-clip telemetry |
| `R-CORE-SHADER-12.6` | `dxmt9-shader-air-batch-gate-selftest` | Intentional bit-flip / discard / constant-bug mutation test proves Stage 3 fails with exact `mismatches[]` record |
| `R-CORE-SHADER-12.7` | `dxmt9-shader-air-batch-gate-selftest` | Validated `dxmt9.d3dbc_batch_gate_report.v1` JSON schema emission |
| `R-CORE-SHADER-12.8` | `dxmt9-shader-air-batch-gate` (`--agx-audit`) | Optional `applegpu` AGX batch audit (`stack_ops`, `todo_ops`, `sample_mask`, `zs_emit`, `insn_ratio`) |
| `R-CORE-SHADER-12.9` | `dxmt9-shader-air-batch-gate` (local benchmark caches) | Batch pass over local `DXMT9_DUMP_SHADER_BYTECODE_DIR` caches (3DMark05/06, SFIV) before wild A/B |
