---
domain: shader-codegen
workload: 3DMark05 GT1
title: "Shader Codegen — translated-VS temp/scratch trim and offline Metal compiler inspection - Historical Log"
type: domain-log
status: historical
updated: 2026-12-12
source: docs/performance/shader-codegen/index.md; docs/performance/overview.md
related: docs/performance/shader-codegen/index.md; docs/performance/shader-codegen/overview.md
---

# Shader Codegen — translated-VS temp/scratch trim and offline Metal compiler inspection - Historical Log

> Full historical detail moved from the former top-level `shader-codegen.md` overview.
> Keep [overview](overview.md) current and compact; append long-running chronology,
> rejected paths, and detailed synthesis here only when it is not already captured in
> one-experiment leaf documents.

---

# Shader Codegen — translated-VS temp/scratch trim and offline Metal compiler inspection

> Part of the 3DMark05 GT1 GPU-bottleneck investigation. Root map: [Performance overview](../overview.md).

## Scope & question

This domain attacks the hidden `VS Buffer Device Memory Bytes Written` bucket
from the **translated-shader codegen** angle: does the conservative shape of
dxmt9's translated vertex shaders (the 32-slot `float4 r[]` temp array, the
8-slot `outTexcoord[]` output scratch, the wide `VSOut` return struct) inflate
the bucket? It pairs runtime A/B trims with offline Apple Metal compiler/IR
inspection (`xcrun metal`, metallib, objdump) to separate source-visible MSL
shape from what the compiler and backend actually emit. The unanimous result:
codegen-visible shape is **not** the owner — the bucket lives below the
AIR-visible shape.

## Hypotheses & verdicts

| # | Hypothesis | Verdict | Evidence |
|---|-----------|---------|----------|
| H1 | The conservative `float4 r[32]` translated temp array inflates the VS write bucket | rejected | shader-codegen-temps.01 |
| H2 | The conservative `float4 outTexcoord[8]` output scratch inflates the bucket | rejected | shader-codegen-scratch.01 |
| H3 | Compiler-visible IR (return + scratch) is large enough to own the bucket | rejected | shader-codegen-offline.01 |
| H4 | The Metal compiler cannot see VSOut structural reductions, so source width is the lever | rejected | shader-codegen-offline.02 |

## Historical verification methods

- **Retired `DXMT9_TRIM_VERTEX_TEMPS=1`** — sized `r[]` from observed max temp index;
  proves the source-visible temp array is decoupled from the Xcode VS-write
  counter. The knob, wrapper flag, and cache-key bit were removed on 2026-08-10.
- **Retired `DXMT9_TRIM_VS_OUTPUT_SCRATCH=1`** — sized `outTexcoord[]` from
  emitted texcoord usage and proved the output scratch is decoupled too. The
  knob, wrapper flag, and cache-key bit were removed on 2026-08-10.
- **`xcrun metal` + metallib offline compile** (`analyze_metal_shader_codegen.py`)
  — compiles the matched top MSL with Apple's toolchain and summarizes IR return
  / local scratch without leaving `.air`/`.metallib`; proves the compiler already
  DCEs `r[32]` and quantifies the Xcode/IR ratio.
- **AIR objdump** (`xcrun metal -frecord-sources -gline-tables-only -c` +
  `xcrun metal-objdump`) — proves the top VS functions have zero AIR
  allocas/stores (`readonly` attr), ruling out frontend AIR-level spills.
- **`analyze_metal_shader_variants.py`** — offline structural-variant classifier
  (original / live-vsout / position-only); proves the compiler does see VSOut
  reductions (`184B → 36/52B → 16B`) even though runtime trims did not move the
  bucket. Offline-only; does not replace a runtime counter A/B.
- Finalizer gates that enforced rejection:
  `--require-top-vs-buffer-write-decrease`,
  `--require-top-unexplained-buffer-write-decrease`,
  `--max-top-unexplained-buffer-write-ratio 0.50`.

## Experiment dependency graph

```mermaid
flowchart TD
  classDef accepted fill:#d6f5d6,stroke:#2b7a2b,color:#063
  classDef rejected fill:#f8d7da,stroke:#a33,color:#600
  classDef open fill:#fff3cd,stroke:#a80,color:#640

  Temps["temps.01\nDXMT9_TRIM_VERTEX_TEMPS=1\nr[] 32→1\nGPU -3.38%, VS write +0.00%\n(1627.32 MiB stable)"]
  Scratch["scratch.01\nDXMT9_TRIM_VS_OUTPUT_SCRATCH=1\noutTexcoord[] 8→1\nGPU +1.12%, VS write -0.00%"]
  Offline1["offline.01\nxcrun metal + metallib\nIR return 184B, scratch 128B\nXcode/IR 6.3-8.7x; r[32] DCE'd"]
  Offline2["offline.02\nanalyze_metal_shader_variants.py\nIR return 184B→36/52B→16B\ncompiler sees structural change"]
  Concl["Conclusion:\ncompiler already optimizes visible temps;\nowner is below AIR (hidden TVB backend)"]

  Temps -->|rejected -> next| Scratch
  Scratch -->|narrowed-from| Offline1
  Offline1 -->|narrowed-from| Offline2
  Temps -->|explained by| Offline1
  Offline2 --> Concl
  Offline1 --> Concl

  class Temps,Scratch,Offline1,Offline2 rejected
  class Concl open
```

## Results synthesis

Every codegen-side lever was tried and rejected. The runtime trims
(shader-codegen-temps.01, shader-codegen-scratch.01) demonstrably changed
the generated MSL (`r[32]→r[1]`, `outTexcoord[8]→outTexcoord[1]`) yet left
`top_vs_buffer_write_mib` flat at ~`1627.3 MiB` with
`top_unexplained_buffer_write_ratio = 1.000`; the only movement was uncorrelated
GPU-time noise (`-3.38%` then `+1.12%`). Offline compilation
(shader-codegen-offline.01) then explained *why*: the Apple compiler already
DCEs the large `r[32]` array, leaving a single `128B` scratch and a `184B` IR
return — and the AIR objdump shows zero stores/allocas in the top VS functions.
The measured Xcode VS write is `6.3x`–`8.7x` larger than that IR return
(`1151–1603 B/invocation` vs `184 B`), so the visible/AIR shape simply cannot
account for the bucket. The variant study (shader-codegen-offline.02)
confirmed the compiler *does* honour structural VSOut reductions
(`184B → 36/52B → 16B`), which closes the last "maybe the compiler can't see it"
escape: the bucket is below source-visible VSOut return width.

Settled: source-visible temp width, output scratch, IR return/scratch, and
AIR-level spills are all rejected as the first-order owner. Open within this
domain: nothing further on the codegen axis is expected to move the counter — the
investigation hands off to hidden-backend storage. The next useful lever is a
legal Metal pipeline/backend shape that changes hidden vertex/tiler/parameter
storage, or a reduction in submitted indexed primitive work (VS invocations).

## Historical recipe status

The runtime temp/scratch A/B recipes cannot be rerun because their knobs,
wrapper flags, and cache-key bits were removed on 2026-08-10 after both paths
were rejected. The offline compiler analysis remains available for existing or
new shader dumps:

```sh
python3 scripts/perf/analyze_metal_shader_codegen.py \
  traces/<run>/analysis/frame60-shader-dump-summary.csv \
  --shader-dir traces/<run>/analysis/shaders/msl \
  --output traces/<run>/analysis/frame60-codegen.md \
  --csv-output traces/<run>/analysis/frame60-codegen.csv
```

The original commands and measurements above remain historical evidence. See
`agents/rules/environment_variables.rules.md` for live env-var meanings and
`agents/rules/debug_xcode_metal.rules.md` for the full workflow.

## Cross-references

- [Performance overview](../overview.md) — active performance model and shader-codegen findings.

## Historical Note

Summary migrated from the retired 3DMark05 overview:

### From Central finding (read this first)

- dxmt CPU-side writers (argbuf/transient/cbuf ≈ 0.4 MiB), nor
- visible MSL `VSOut` width (184 B), nor
- AIR-visible shader scratch (128 B).
