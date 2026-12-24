---
type: "Spec Requirements"
title: "Shader IR and Translator Requirements"
description: "D3D9 / Shader requirements and compatibility contracts."
tags: [specs, d3d9, shader, requirements]
---

# Shader IR and Translator Requirements

The dxmt9 shader translator turns D3D9 vertex and pixel shader bytecode (SM1.x /
SM2.x / SM3.x) into a Metal Shading Language (MSL) translation unit that the
backend can compile, archive, and bind to a Metal pipeline. This spec covers
the **intermediate representation (IR)** that sits between the decoder and the
MSL emitter, the analysis and transformation passes that consume it, the
emission contract, and the precision / VSOut policy that the translator must
honour.

Scope:

- D3D9 programmable VS / PS bytecode decoding and MSL emission.
- Fixed-function (FFP) shader generation, where the IR layer accepts a
  derived `FFPKeyVS` / `FFPKeyPS` instead of a bytecode blob.
- Half-pixel offset injection, alpha-test fixup, `D3DFVF_XYZRHW` NDC fixup,
  and other D3D9 → Metal semantic rewrites that live inside the translator.
- Shader cache hashing and archive integration.

Out of scope (owned by other specs):

- Pipeline state object selection, draw encoding, and per-draw binding —
  `specs/backend/draw-uniforms/` and the rest of `specs/backend/`.
- D3D9 COM-side shader objects (`IDirect3DVertexShader9`,
  `IDirect3DPixelShader9`) — `specs/d3d9/requirements.md` §10 and §11.
- D3D9 texture / surface format mapping that drives `texture2d<T>` element
  type — `specs/d3d9/formats/`.
- Presentation, swap chain, and `CAMetalLayer` ownership — `specs/d3d9/wsi/`.
- Wine `winemetal` bridge ABI — `specs/winemetal/`.

The implementation structure remains DXMT-compatible: the IR, all analysis
passes, and MSL emission are stateless value transforms (`R-ARCH-*` data-
oriented design), exercisable without Wine, Metal, or GPU timing. Runtime
shader-pixel probes are evidence, not a substitute for IR-level tests.

Traceability:

- `R-CORE-6.*` (in `specs/d3d9/requirements.md` §6 Shaders) — D3D9 shader COM
  lifetime, programmable / FFP boundary, and the parent purity contract
  (`R-CORE-6.7`) that this spec refines.
- `R-CORE-7.2` — `D3DFVF_XYZRHW` NDC conversion responsibility (delegated to
  the translator; see §2.3 here).
- `R-BACK-*` (in `specs/backend/`) — PSO build, archive lifecycle, and draw
  encoding consume the emitted MSL/AIR and the resulting `MTL4Archive`.

---

## 1. IR Data Model

**R-CORE-SHADER-1.1** The shader translator must expose an in-memory IR value type
that represents one decoded D3D9 shader module. The IR is the only required
interchange format between bytecode decode and MSL emission; the IR is not
required to be SPIR-V, AIR, LLVM IR, DXIL, or any other external standard IR.

> Implementation note: the current struct is named `SpirvModule`
> (`src/dxmt9/shader/dxmt9_d3d9_bytecode.hpp`) for historical reasons. The spec-level
> term is *ShaderIR*. The struct must not be confused with a SPIR-V module;
> `words` carries the raw D3D9 token stream, not SPIR-V opcodes.

**R-CORE-SHADER-1.2** The IR must carry, at minimum:

- the raw shader token stream (for hashing and archive replay);
- the shader stage (`Vertex` / `Pixel`);
- the shader-model major / minor version;
- a decoded instruction array with operands, swizzles, masks, modifiers, and
  the `_pp` (partial precision) hint preserved per-instruction;
- the per-sampler `TextureType` inferred from `dcl_*` sampler declarations;
- a stable 64-bit hash derived from the raw token stream.

**R-CORE-SHADER-1.3** The IR must be a value type: copyable, comparable for
equality through its hash, and free of pointers into caller-owned memory after
construction. Decoded instructions must not retain spans into the original
bytecode buffer; the IR must own its instruction storage.

**R-CORE-SHADER-1.4** The IR hash must be deterministic across processes and
builds for the same byte-for-byte input shader. The hash is the primary cache
key input; consumers may extend it (see §6) but must not replace it.

**R-CORE-SHADER-1.5** Decoding malformed or unsupported shader bytecode must
report a translator error and must not produce a partially populated IR. The
translator must not silently emit MSL for an IR that failed to decode every
instruction.

**R-CORE-SHADER-1.6** A separate FFP shader source path may bypass IR construction
and emit MSL directly from `FFPKeyVS` / `FFPKeyPS`. The FFP path must still
produce a hash-keyed cache entry and must honour every semantic requirement in
§2.

---

## 2. Semantic Translation Contract

This section consolidates D3D9 → Metal semantic rewrites that the translator
owns. They were previously split between `specs/d3d9/spec.md` §5 (FFP key),
§7 (half-pixel offset), and §8 (alpha test); the translator must now treat
them as a single coherent contract.

### 2.1 Fixed-Function Pipeline Key

**R-CORE-SHADER-2.1** When no programmable VS or PS is bound, the D3D9 core must
derive `FFPKeyVS` and `FFPKeyPS` from `DeviceState` and hand them to the
backend as a `ShaderRef`. The key is a value type and contains no pointers,
handles, or COM references.

**R-CORE-SHADER-2.2** Two FFP keys that compare equal must produce byte-identical
MSL. Two FFP keys that compare unequal must produce a separately cached
shader; the translator must not collapse semantically distinct keys.

### 2.2 Half-Pixel Offset

**R-CORE-SHADER-2.3** Programmable vertex shaders must have a half-pixel-offset
fixup injected before MSL emission. The fixup adds `oPos.xy += c_fixup.xy *
oPos.w`, where `c_fixup` is `(1 / viewportWidth, 1 / viewportHeight)` supplied
through the constant-buffer slot reserved for translator-injected values.

**R-CORE-SHADER-2.4** Fixed-function shaders must include the same half-pixel
fixup in the FFP emit path.

**R-CORE-SHADER-2.5** `D3DFVF_XYZRHW` (pre-transformed) inputs must be converted
to Metal NDC inside the vertex shader using the viewport `Width` / `Height`
supplied through the translator-injected constant block. The translator must
not assume the application has done the NDC conversion itself.

### 2.3 Texture V-Axis Policy

**R-CORE-SHADER-2.6** The translator must not introduce a global `v = 1.0 - v`
rewrite around `texld`, `TEX`, `TEXLDB`, `TEXLDP`, `TEXLDD`, or `TEXLDL`. D3D9
texture coordinate orientation must be preserved verbatim from the bytecode.

**R-CORE-SHADER-2.7** Vertical-inversion symptoms must be triaged in resource
upload / readback orientation, surface addressing, or viewport mapping. They
must not be papered over by a translator-side flip.

### 2.4 Alpha Test

**R-CORE-SHADER-2.8** `D3DRS_ALPHATESTENABLE` with `D3DRS_ALPHAFUNC` and
`D3DRS_ALPHAREF` must be emitted as a `discard_fragment()` conditional at the
end of the pixel shader. The reference value is supplied through the
translator-injected constant block.

**R-CORE-SHADER-2.9** Each distinct `(alphaTestEnable, alphaTestFunc)` pair must
produce a separately cached shader variant. The alpha-test state must
participate in the IR cache key (§6).

### 2.5 Debug Bisect Flags

**R-CORE-SHADER-2.10** The translator must support the following debug-only
toggles, off by default, with scope strictly limited as listed:

| Flag | Scope |
|---|---|
| `DXMT9_DEBUG_FLIP_VERTEX_Y` | translated VS clip-space output only |
| `DXMT9_DEBUG_FORCE_PIXEL_V_FLIP` | translated PS texture sampling only |
| `DXMT9_DEBUG_FORCE_FRAGMENT_COLOR` | translated PS final colour write only |
| `DXMT9_DEBUG_FORCE_FULLSCREEN_VERTEX` | translated VS position output only |

These flags must not bleed into other semantic decisions; in particular,
`DXMT9_DEBUG_FLIP_VERTEX_Y` must not disable the half-pixel fixup.

### 2.6 SM 1.x Output Clamp

**R-CORE-SHADER-2.11** Pixel shaders with shader-model major version `1`
(`ps_1_0` through `ps_1_4`) MUST clamp their colour output to `[0, 1]`
before emitting it as the final fragment colour. SM 2.0 and SM 3.0
pixel shaders MUST NOT be clamped. The clamp is a translator
obligation, not a render-state setting: D3D9 specifies SM 1.x output
as `[0, 1]`-saturated, MSL does not clamp by default, and wined3d's
GLSL emitter applies the same clamp for the same reason. The clamp
must respect the per-output precision plan: a `Float` output is
clamped against `0.0` / `1.0`, a `Half` output against `0.0h` / `1.0h`.

### 2.7 Reciprocal Edge Semantics

**R-CORE-SHADER-2.12** `RCP` lowering MUST preserve the sign of its source.
The translator MUST NOT clamp the source to a positive epsilon. A zero source
maps to infinity according to the D3D9 instruction contract.

**R-CORE-SHADER-2.13** `RSQ` lowering MUST take the absolute value of its
source before the reciprocal square root. It MUST NOT clamp zero to an
epsilon; a zero source maps to infinity. Both vertex and pixel lowering paths
must implement the same edge semantics.

**R-CORE-SHADER-2.14** `POW` lowering MUST evaluate `abs(src0)^src1` and
replicate the scalar result. Both the GPU emitter and the PE software vertex
interpreter MUST apply the absolute value before exponentiation.

**R-CORE-SHADER-2.15** A pixel-shader `vPos` / `D3DSPR_MISCTYPE` position
input MUST expose D3D9 integer pixel-center coordinates. Because Metal
`[[position]]` exposes half-integer pixel centers, the translator MUST subtract
`(0.5, 0.5)` from `xy` only. It MUST preserve Metal-provided `z` and `w`.
The Wine `d3d9/visual.c:test_fragment_coords` fractional-position oracle and
absolute-coordinate probes under viewport, scissor, and MRT state gate this
conversion.

**R-CORE-SHADER-2.16** Shader-model 2 and 3 `TEX` lowering MUST preserve the
instruction-control field. `TEXLDP` MUST divide a non-cube sampling coordinate
by its fourth component before selecting the texture-dimensional coordinate.
Outside the FETCH4 compatibility route, `TEXLDB` MUST use the fourth component
as an instruction LOD bias, added to the bound sampler's
`D3DSAMP_MIPMAPLODBIAS`. FETCH4's gather operation suppresses both bias sources,
matching its D3D9 compatibility behavior. Unsupported or combined control
encodings MUST fail closed instead of silently sampling as ordinary `TEX`.

---

## 3. Precision and VSOut Layout

This section defines the shader-layer precision boundary and `VSOut` layout
contract.

> **Precision scope decision (2026-12-13):** Shader-body ALU FP16 (`_pp` /
> `D3DSPDM_PARTIALPRECISION` arithmetic demotion) and per-output `VSOut` FP16
> are explicitly **out of scope (non-goals)** for D3D9→Metal translation.
> All shader ALU executes in exact FP32, matching desktop D3D9 GPUs and
> DXVK/D9VK (`dxso_decoder.cpp` parses `_pp` and `dxso_compiler.cpp` ignores it
> completely). Production FP16 is strictly restricted to **format-proven
> lossless I/O boundaries**:
> - **Texture fetches (`halfSampleSafeMask`)**: `texture*<half>` sampling
>   (`air.sample_texture_*.v4f16`, widened immediately to FP32) only when the
>   bound texture pixel format has `<= 16-bit` precision (`UNORM8`, `BC1–3`,
>   `RGBA16Float`; never `R32F`/`RG32F`/`RGBA32Float` or depth formats).
> - **Fragment color outputs (`halfColorOutputMask`)**: `half4` fragment output
>   only when the bound render target pixel format has `<= 16-bit` precision
>   (`BGRA8Unorm`, `RGBA8Unorm`, `RGBA16Float`; never `RGBA32Float`).
>
> Rationale: D3D9 `_pp` is a historical hint, not a sound value-range proof
> (real shaders such as S.T.A.L.K.E.R. CoP `accum_volumetric_sun.ps` attach
> `_pp` to `mul_pp(-0.3, rcp_pp(0.0))` and world-space `dp4_pp(m_shadow, P)`,
> overflowing FP16 into `NaN` loop runaway and distant shadow quantization),
> and runtime constant buffers (`c[N]`) prevent sound static range proofs on
> general D3D9 shaders.

### 3.1 Per-Register Precision (Historical Opt-In / Non-Goal for Production)

**R-CORE-SHADER-3.1** All production shader ALU registers execute in `Float`
(FP32). ALU and `VSOut` FP16 promotion (`R-CORE-SHADER-3.10`) is explicitly out
of scope; format-proven lossless I/O FP16 (`halfSampleSafeMask` texture fetches
and `halfColorOutputMask` color outputs) is the sole FP16 surface.

**R-CORE-SHADER-3.2** A register classified as `Half` must be emitted as a
`half` / `half2` / `half3` / `half4` MSL type. A register classified as
`Float` must be emitted as `float` / `float2` / `float3` / `float4`.

**R-CORE-SHADER-3.3** The translator must preserve the D3D9 `_pp` (partial
precision) instruction modifier through decoding. The precision pass (§4.4)
may treat `_pp` as a hint that the result register is safe to classify as
`Half`, subject to mandatory-Float rules below. `_pp` is necessary but not
sufficient for `Half`: a register or output field may be classified `Half`
only when every reaching write into that value is half-safe and every
consumer either accepts `Half` or has an explicit boundary cast. If a register
has mixed `_pp` and non-`_pp` writes and the pass cannot prove component-local
safety, the whole register must remain `Float`. In particular, preserving the
modifier must not by itself emit an eager `float -> half -> float` destination
conversion; without a proved `Half` classification, execution remains full
precision.

### 3.2 Mandatory Float Regions

**R-CORE-SHADER-3.4** The following must always be classified as `Float`,
overriding any `_pp` hint or opt-in policy:

- VS position output (`oPos`, `o0` in vs_3_0).
- PS depth output (`oDepth`).
- Any texture-coordinate register at a sample site. MSL's
  `texture2d<T>::sample(sampler, float2 coord)` overload requires float
  texture coordinates regardless of `T`.
- Any register sourced by an instruction whose MSL counterpart requires
  float (e.g. `dsx`, `dsy` in fragment shaders that are not part of an
  inlinable half-overload set).
- Any register that crosses a stage boundary where the consumer requires
  float (e.g. a VS output read by a PS stage-in that is classified as
  Float).

### 3.3 VSOut Layout

**R-CORE-SHADER-3.5** The emitted VSOut layout MUST be parameterised by a
`VSOutLayout` value type produced either by the VSOut liveness pass (§4.5)
when it is enabled, or by a conservative default when it is disabled. The
conservative default MUST emit every field the VS writes, plus the
mandatory-Float fields in §3.2. Changing the default to a trimmed layout is
a behaviour change and MUST go through §3.10's promotion gate, not silent
adoption.

**R-CORE-SHADER-3.6** When the VSOut liveness pass is enabled, the emitted
layout MUST equal the pair-local union: fields written by the VS and read by
the paired FS, plus the mandatory-Float fields in §3.2. A field that is
written by the VS but not read by the paired FS MAY then be omitted; a field
that the FS reads MUST NOT be omitted regardless of VS reachability.

**R-CORE-SHADER-3.7** The VSOut precision policy is per-field. A field may be
classified `Half` only when:

- the VS writer has no Float-mandatory ancestry into that field; and
- the FS reader does not require Float at the consumer site; and
- the field is not the position output.

**R-CORE-SHADER-3.8** Position output precision must always be `Float`
regardless of policy (a duplicate of §3.4 for emphasis: this is the most
load-bearing invariant for correctness).

### 3.4 Opt-In Policy

**R-CORE-SHADER-3.9** Shader ALU and `VSOut` half-precision emission is retired
and out of scope (all shader ALU executes in exact FP32, matching desktop D3D9
GPUs and DXVK/D9VK).

**R-CORE-SHADER-3.10** Closed as wontfix / out-of-scope (2026-12-13); format-proven
lossless I/O FP16 (`halfSampleSafeMask`, `halfColorOutputMask`) covers the
sound FP16 surface without ALU/VSOut range hazards.
builds. Promotion without measurable counter movement is forbidden — a
correctness-equivalent rewrite that does not move the counter is correctness
debt without payoff.

---

## 4. Analysis and Transformation Passes

### 4.1 Pass Purity

**R-CORE-SHADER-4.1** Every IR analysis or transformation pass must be a pure
value transform: input is the IR (and optionally a prior pass's plan
output); output is a value-type plan, annotation set, or transformed IR.
Passes must not call Metal, Objective-C, Wine, or any system framework.
Passes must not depend on per-process or per-device state.

**R-CORE-SHADER-4.2** Passes must be deterministic. The same input IR must
produce the same plan bytes across runs and across processes.

**R-CORE-SHADER-4.3** Pass output is a candidate input to the IR cache key. A
pass whose output changes the emitted MSL must contribute to the cache key
(§6).

### 4.2 Required Passes

**R-CORE-SHADER-4.4** The IR analysis surface must expose:

- **Constant usage**: which `c`-register ranges are read; whether constants
  are mutable; presence of float, int, and bool constant declarations.
- **Sampler usage**: per-sampler-slot boolean indicating whether the slot is
  referenced.
- **Vertex output semantics**: per-output mapping to D3DDECLUSAGE values
  (position, texcoord, color, secondary color, fog, point size), preserving
  usage index.
- **Pixel input semantics**: matching per-input mapping with centroid
  interpolation flag.
- **Max written temp register index**: highest `r`-register index written;
  drives fragment `r[]` sizing and remains advisory for the conservative
  vertex array.
- **Vertex output scratch usage**: highest mapped or indexed texcoord output;
  remains a pure analysis even though the default vertex `outTexcoord[]`
  scratch stays at the conservative maximum.

**R-CORE-SHADER-4.5** The required-pass set is the minimum needed for a correct
default emit. Removing any of these passes must fail an audit test.

### 4.3 Optional / Opt-In Passes

**R-CORE-SHADER-4.6** Optional passes are tracked in `specs/d3d9/gap.md` until their
correctness oracle (§8) is green:

- VSOut liveness (default enabled `1` via `DXMT9_TRIM_UNUSED_VARYINGS`; `0` opts out).
- Lossless format-proven I/O FP16 (`halfSampleSafeMask`, `halfColorOutputMask`; default enabled). Shader ALU / `VSOut` FP16 is retired as out of scope.

**R-CORE-SHADER-4.7** An optional pass must contribute to the cache key only
when it is enabled. When it is disabled, its absence must not change the
emit relative to an IR cached before the pass was introduced.

### 4.4 Precision Inference Pass

**R-CORE-SHADER-4.8** A precision inference pass must accept the IR (and the
paired FS stage-in plan for VS, or paired VSOut plan for FS) and produce a
plan with three fields:

- per-temp-register `Precision`;
- per-output-register `Precision`;
- a list of `(instruction index, operand index)` cast-insertion sites where
  the emitter must inject a `float ↔ half` conversion.

The plan must be conservative for mixed writes. A temp or output register may
be classified `Half` only if all reaching writes are either `_pp` writes or
come from a pass-owned opt-in source such as VSOut-only half precision, and no
mandatory-Float ancestry reaches that register. Otherwise the register must be
classified `Float`.

**R-CORE-SHADER-4.9** The precision plan must satisfy §3.4 (mandatory Float
regions) as a precondition of MSL emission. A plan that violates §3.4 must
not be passed to the emitter.

### 4.5 VSOut Liveness Pass

**R-CORE-SHADER-4.10** A VSOut liveness pass must accept the VS IR and the FS
pixel-input semantics and emit a `VSOutLayout` value carrying per-field
emit / omit decisions for texcoords, color, secondary color, fog factor,
point size, and position.

**R-CORE-SHADER-4.11** The VSOut liveness plan must be the sole authority for
the emitted VSOut struct shape. The emitter must not add a field that the
liveness plan omitted, and must not omit a field the plan emitted.

---

## 5. MSL Emission

**R-CORE-SHADER-5.1** The MSL emitter must accept the IR, the set of analysis
plans (§4), and the `ShaderSourceContext` (FFP variant key, prelude
options) and produce a complete MSL translation unit string. Output is one
string per shader stage.

**R-CORE-SHADER-5.2** Emission must be deterministic. Same inputs must produce
byte-identical MSL output across runs, processes, and architectures.

**R-CORE-SHADER-5.3** Emission must not perform decode-level validation.
Validation is the decoder's responsibility (§1.5) and the pass layer's
responsibility (§4.9). The emitter assumes its inputs are well-formed.

**R-CORE-SHADER-5.4** Emission must not introduce non-determinism such as
hash-map iteration order, timestamps, or pointer addresses. Internal
ordering must be deterministic (e.g. fixed-size arrays indexed by IR
register number, sorted vectors).

**R-CORE-SHADER-5.5** The emitter must produce MSL that compiles under the
shipping Apple `metal` toolchain for every shader in the dxmt9 conformance
corpus. Failure to compile is a translator bug, not an application bug.

**R-CORE-SHADER-5.6** Every spec-defined variant axis MUST be classified as
exactly one of:

- **Function constant**: same emitted MSL, value supplied at PSO build
  time via `[[function_constant(id)]]` or pushed via a uniform / constant
  slot, no new `MTLLibrary` compile, no new cache key entry. Use this for
  axes whose only effect is a scalar value (alpha-test reference, fog
  parameters, viewport fixup constants, `c_fixup` for half-pixel offset).
- **Library variant**: different emitted MSL/AIR, new cache key entry,
  separate `MTL4Archive` slot, separate compile. Use this only for
  axes whose effect changes code shape (FFP key, alpha-test
  enable / func, SM-version clamp, half-precision opt-in, half-pixel
  emit mode, V-flip / fragment-colour debug toggles).

A pass plan whose output changes emitted MSL bytes MUST be classified
library-variant and MUST contribute to the cache key (§6). A pass plan
whose output only changes scalar values pushed at runtime MUST be
classified function-constant and MUST NOT contribute to the cache key.
Misclassification is a contract violation: a library variant treated as
a function constant produces wrong output; a function constant treated
as a library variant explodes the archive.

---

## 6. Cache, Hash, and Archive

**R-CORE-SHADER-6.1** The cached shader hash key must be a deterministic
function of:

- the IR hash (§1.4);
- the `ShaderSourceContext` (FFP variant key, prelude options, argbuf
  layout id);
- every enabled optional pass's plan-output (§4.7);
- the alpha-test variant key (§2.9);
- the half-precision opt-in state (when enabled);
- any other env-derived debug toggle that changes emitted MSL bytes.

**R-CORE-SHADER-6.2** Two cache keys that compare equal must correspond to
byte-identical MSL. Two cache keys that compare unequal must not collide
with probability detectable in normal operation (64-bit-or-wider hash).

**R-CORE-SHADER-6.3** Archive load and save must respect
`DXMT9_DISABLE_SHADER_ARCHIVE`. When disabled, the translator must continue
to function without archive persistence.

**R-CORE-SHADER-6.4** Archive prewarm must honour `DXMT9_PREWARM=full|lazy|
disabled`. The selected mode must be resolved once at process init.

---

## 7. Diagnostics and Debug Knobs

**R-CORE-SHADER-7.1** `DXMT9_DUMP_SHADER_BYTECODE_DIR`, when set, must cause the
decoder to write each decoded shader's raw token stream to the named
directory keyed by IR hash. The dump format must round-trip through the
decoder.

**R-CORE-SHADER-7.2** `DXMT9_DUMP_SHADER_DIR`, when set, must cause the emitter
to write each emitted MSL translation unit to the named directory keyed by
(IR hash, source hash). The source hash must be sufficient to disambiguate
multiple plan combinations that share an IR hash.

**R-CORE-SHADER-7.3** The shader layer's contract here is to expose stable
IR hashes (R-CORE-SHADER-1.4) and stable source hashes (R-CORE-SHADER-7.2)
in a form that backend perf-attribution tooling can consume as opaque keys.
The consumer contract for any specific perf env var (for example
`DXMT9_PERF_ENCODER_BREAKDOWN`) belongs to the backend / perf-attribution
spec and MUST NOT be redefined here.

**R-CORE-SHADER-7.4** All translator-owned environment variables must appear in
`docs/env/index.md` with documented default,
scope, and intended use. A new translator env var that does not appear in
that file must fail review.

---

## 8. Audit and Test Surface

**R-CORE-SHADER-8.1** Every required pass (§4.2) must have a golden test under
the `dxmt9-shader-transform-spec` (or equivalent) target. Each test takes a
fixed IR (or hand-built `SpirvModule`) and asserts the produced plan
bytes against a snapshot.

**R-CORE-SHADER-8.2** Each emitter must have a determinism test that runs the
same IR / plan combination twice and asserts byte-equal MSL output.

**R-CORE-SHADER-8.3** Half-precision and other optional passes whose output
changes observable pixel behaviour MUST have a **multi-axis** correctness
oracle as a precondition for default-on promotion (§3.10). A shader-local
fixed-grid comparison is insufficient. The oracle MUST cover:

- a **paired VS + FS replay** (not a standalone shader); the relevant
  precision boundary is between stages, so single-stage tests miss the
  hazard surface;
- a **state-class taxonomy** that enumerates at minimum
  `{depth-write opaque, depth-read no-blend, depth-read blend-off,
  depth-read alpha-blend, depth-read screen-blend}`; previous validation
  work showed that depth-read / color-write reorders fail in classes
  hidden by depth-write-opaque coverage;
- an **active-pixel coverage gate**: per-replay active-pixel ratio MUST
  exceed a documented threshold, because sparse-coverage replays produced
  false-negative passes in prior validation work and MUST NOT count as
  evidence;
- **per-output tolerance**: colour ≤ 1 LSB per channel; depth exact (any
  rounding changes z-fight ordering); alpha exact (alpha rounding cascades
  through blend equations);
- **counter gate**: at least one Xcode encoder export proving that
  `VS Buffer Device Memory Bytes Written` (or the analogous counter for
  the pass under test) actually moves in the intended direction at
  baseline scale.

**R-CORE-SHADER-8.4** Existing audits must continue to enforce:

- counter-table consistency for any new perf counter the IR layer surfaces
  (`scripts/check/audit_perf_counter_table.py`);
- counter-callsite presence
  (`scripts/check/audit_perf_counter_callsites.py`);
- environment-variable documentation as in §7.4;
- **Wine D3D9 PE conformance** as the public-ABI oracle. The PE binaries
  `tests/conformance/d3d9/dxmt9-d3d9-conformance.exe` (mapped in
  `tests/conformance/d3d9/MANIFEST.toml` to Wine `dlls/d3d9/tests/`
  sources) gate translator correctness against the same shader inputs
  third-party D3D9 implementations are validated against. A translator
  change that fails a previously-passing manifest entry is a regression;
  a change that asks for a passing entry to be downgraded requires an
  explicit gap.md row.
- **vkd3d-shader `.shader_test` corpus** as the SM 1.x / 2.x / 3.x
  decoder oracle for D3DBC edge cases (relative addressing, predicate
  registers, ps_1_x texture instructions, partial precision hints,
  TEXKILL, TEXLDP / TEXLDB instruction controls, vPos / vFace). Imported
  fixtures MUST record upstream source, URL, commit, model, opcode coverage,
  and license scope per
  `agents/rules/codebase_conventions.rules.md` License And Reference
  Policy. Refreshes MUST include a drift check against a local vkd3d checkout
  or explicitly document why the fixture is frozen. The corpus is a behaviour
  reference, not an ABI dependency, and importing vkd3d source code is out of
  scope.

**R-CORE-SHADER-8.5** The precision inference pass (§4.4), once implemented,
MUST have a property or model-checking validation suite. The suite MUST prove
or exhaustively test, over a bounded IR model, that:

- the `{Half, Float}` lattice converges monotonically toward `Float`;
- mandatory-Float regions (§3.2) are never classified `Half`;
- mixed `_pp` / non-`_pp` reaching writes remain `Float` unless a documented
  component-local proof exists;
- every precision boundary crossing has a corresponding cast-insertion site.

**R-CORE-SHADER-8.6** The VSOut liveness pass (§4.5) MUST have an exhaustive
set-equation validation over the finite semantic-field domain. For every
generated `(VS_written, FS_read, mandatory)` tuple, the emitted layout MUST
equal `(VS_written ∩ FS_read) ∪ mandatory`, position MUST be emitted, and no
FS-read field may be omitted.

**R-CORE-SHADER-8.7** Cache-key and variant-axis completeness MUST be validated
by an exhaustive axis-toggle suite. For every spec-defined axis, the suite MUST
show that:

- axes classified as library variants change the cache key whenever they change
  emitted MSL bytes;
- axes classified as function constants or runtime constants do not create a
  new MSL cache key;
- equal cache keys correspond to byte-identical MSL output;
- every spec axis is classified into exactly one variant bucket.

**R-CORE-SHADER-8.8** D3DBC decoder safety MUST be validated with grammar-based
fixtures or fuzzing plus sanitizer coverage. The suite MUST assert that
malformed bytecode never produces a partial IR, token advancement cannot read
past the supplied bytecode, opcode operand counts are respected, and vkd3d
drift-check fixtures cover imported decoder-oracle cases.

**R-CORE-SHADER-8.9** Emitter determinism and pass purity MUST be validated by
repeat-run and static-audit coverage. The same `(IR, plan, ShaderSourceContext)`
triple MUST produce byte-identical MSL; pass and emitter code MUST NOT depend
on process time, pointer identity, unordered container iteration, Wine, Metal,
or environment variables except for documented `ShaderSourceContext` inputs.

**R-CORE-SHADER-8.10** **SM 1.x output clamp version gating.** A property-based
test MUST assert, for every pixel shader IR in a generated population:

```
emit(IR) contains SM1xClampForm  ⟺  IR.major == 1
```

SM 2.0 and SM 3.0 pixel shaders MUST NOT be clamped; SM 1.x pixel shaders
MUST always be clamped (R-CORE-SHADER-2.11). The clamp form is precision-
aware (`clamp(out, 0.0, 1.0)` for Float-emitted output, `clamp(out, 0.0h,
1.0h)` for Half-emitted output per R-CORE-SHADER-3.7); the property checks
for the presence of either form. The generator MUST include adversarial
cases at the SM boundary: a `ps_1_4` IR mutated to `ps_2_0` must lose the
clamp, and the reverse must add it.

**R-CORE-SHADER-8.11** A requirement in this document that is not yet fully
implemented or not yet fully evidenced must have a row in `specs/d3d9/gap.md`.
TODOs must not be hidden inside `requirements.md` or `spec.md`.

**R-CORE-SHADER-8.12** **Offline AGX backend-shape audit.** On Apple Silicon
hosts, representative production shaders emitted by `makeDrawShaderSource` +
`resolveVSOutLayoutForShaderPair` (covering DEF + relative constant reads,
scalar SFU/`.sat`, opaque Early-Z/HSR, alpha-test `sample_mask`, and opaque
FFP) plus committed positive/negative MSL control fixtures MUST pass the
manifest-driven `MTLBinaryArchive` → AGX disassembly audit (`dxmt9-shader-agx-audit`,
governed by `specs/verification/requirements.md` `R-VERIF-9.1`–`9.6`). The
audit complements source-contract tests by verifying compiler-emitted machine
code shape (zero stack spills, no unintended `sample_mask`/`zs_emit`, zero
unrecognized opcodes) and does NOT substitute for `R-CORE-SHADER-8.3`'s
runtime correctness oracle or Xcode GPU counter gates.

---

## 9. Typed SSA ShaderIR (`dxmt9::ir`)

**R-CORE-SHADER-9.1** The translator must provide an ADT-based typed SSA/CFG
intermediate representation (`dxmt9::ir::IrModule`) using strongly typed handle
IDs (`ValueId`, `BlockId`, `InputId`, `OutputId`, `SamplerId`, `ScratchId`),
explicit scalar/vector `ValueType`s, and closed `std::variant` instruction and
terminator payloads. The IR must remain a copyable value type free of raw
external pointers.

**R-CORE-SHADER-9.2** `lowerD3dbcToSsaIr()` must promote non-indexed temporary
(`r0..r31`) and output registers plus compile-time `DEF` constants to SSA
values (`mem2reg`) across structured `IF/ELSE/ENDIF` blocks with explicit `Phi`
nodes, while isolating relative-indexed register accesses into explicit
`ScratchId` storage rather than forcing unindexed registers into arrays.

**R-CORE-SHADER-9.3** A total structural verifier (`verifyIr()`) must validate
SSA single-definition, dominator-tree reachability/dominance, exact operand and
result `ValueType` contracts, lane/swizzle bounds, `Phi` predecessor matching,
and mandatory-Float output invariants (`Position`, `Depth`). Verification
failures must return a structured error without invoking code emitters.

**R-CORE-SHADER-9.4** SSA optimization passes (`optimizeSsaIr()`: constant
folding, algebraic simplification, dominator-scoped CSE, dead-branch folding,
and worklist DCE) must be deterministic pure value transforms that preserve
`verifyIr()` invariants and observable shader semantics.

**R-CORE-SHADER-9.5** `emitSsaIrToMsl()` must emit deterministic, valid FP32
ALU MSL (with format-proven I/O FP16 when contracted) from `IrModule`.

**R-CORE-SHADER-9.6** All `dxmt9::ir` lowering, verification, optimization,
precision, and emission modules must compile and pass native tests without
Wine, Metal, Objective-C++, or external LLVM dependencies.

---

## 10. Clean-Room Direct AIR / `.metallib` Backend (`dxmt9::air`)

**R-CORE-SHADER-10.1** The clean-room AIR backend must serialize `IrModule` into
standard LLVM Bitcode v2 wrapped in an `MTLB` container using LGPL-2.1-or-later
C++20 code (`dxmt9_air_bitcode_writer.*`, `dxmt9_shader_air_emitter.*`), with
zero external LLVM/Clang library dependencies and zero LGPL code imports.

**R-CORE-SHADER-10.2** `emitSsaIrToMetallib()` must be deterministic: equal
`(IrModule, AirEmitOptions)` inputs must produce byte-identical `.metallib`
outputs across calls and processes, including exact FIPS 180-4 SHA-256 bitcode
hashes and `MTLB` section offsets.

**R-CORE-SHADER-10.3** AIR emission must fail closed: invalid IR or any
unsupported opcode/abi feature must return `AirEmitResult{ .ok = false }` with
empty `metallibBytes` and a diagnostic message, allowing callers to fall back
to the MSL emitter cleanly.

**R-CORE-SHADER-10.4** Valid `.metallib` payloads emitted for supported SM2/SM3
shaders must load cleanly via `MTLDevice newLibraryWithData:` and build valid
`MTLRenderPipelineState` objects on Apple Silicon Metal without driver errors.

**R-CORE-SHADER-10.5** The direct AIR backend is default-on for programmable
D3DBC shaders (`DXMT9_SHADER_AIR_BACKEND`, default `1`; set `0` to opt out to
MSL) with automatic fail-closed MSL fallback for FFP, debug overrides, or
unsupported IR. `DXMT9_SHADER_AIR_BACKEND` must be documented in
`docs/env/encoder.md`.

**R-CORE-SHADER-10.6** Any runtime or archive cache consuming AIR-emitted
libraries must isolate AIR cache keys from MSL cache keys so artifacts never
collide across backend modes.

---

## 11. Differential Verification, AGX Binary Audit, and Cold-Compile Benchmark

**R-CORE-SHADER-11.1** `dxmt9-shader-ssa-ir-spec` must include positive and
negative `verifyIr()` tests for every invariant in `R-CORE-SHADER-9.3` as well
as `R-CORE-SHADER-8.5` precision-inference lattice property checks.

**R-CORE-SHADER-11.2** `dxmt9-shader-ssa-ir-spec` must run a software VM
differential property suite comparing decoded D3DBC semantics against pre-opt
and post-opt `IrModule` execution across seeded random SM2/SM3 shaders and
corner-case inputs.

**R-CORE-SHADER-11.3** `dxmt9-shader-air-diff-spec` must run grammar-based
differential fuzzing on Apple Silicon hardware, compiling paired VS+FS programs
through both MSL (`newLibraryWithSource:`) and AIR `.metallib`
(`newLibraryWithData:`), rendering to `RGBA8Unorm` and `RGBA16Float` targets,
and asserting active-pixel coverage, `<= 1 LSB` colour parity, and exact
alpha/discard parity.

**R-CORE-SHADER-11.4** `agx_archive_compile.mm` and `dxmt9-shader-air-diff-spec`
must extract compiled `MTLBinaryArchive` machine code for both MSL and AIR
variants and verify via `subprojects/applegpu` G13 disassembly that AIR output
exhibits zero `stack_store`/`stack_load` spills, zero `TODO` opcodes, and
non-regressing `sample_mask`/`zs_emit` behaviour.

**R-CORE-SHADER-11.5** `dxmt9-shader-air-diff-spec` must measure and report
cold-compile latency comparing `newLibraryWithSource:` (MSL) against
`newLibraryWithData:` (AIR `.metallib`) across distinct shader pairs.

---

## 12. Real-World D3DBC Batch Verification Gate

**R-CORE-SHADER-12.1** An offline native batch verification runner
(`dxmt9-shader-air-batch-gate`) must accept a directory containing captured raw
D3DBC bytecode dumps (`DXMT9_DUMP_SHADER_BYTECODE_DIR`, `*.bin`), validate its
per-bundle `MANIFEST.toml` provenance (`dxmt9.d3dbc_dump_manifest.v1`) by default
unless `--allow-unmanifested` is specified, check alignment and size bounds
(`byteSize % 4 == 0`, `<= 65536` DWORDs, valid D3DBC version header), and
deduplicate identical bytecode payloads deterministically by content hash.

**R-CORE-SHADER-12.2** Third-party D3DBC dumps (`*.bin`, `*.txt`) and per-bundle
`MANIFEST.toml` provenance manifests must remain strictly outside git history in
gitignored local bundles (`experiments/shader-dumps/<bundle-id>/`, ignoring
`experiments/shader-dumps/*` except `README.md`, with `$DXMT9_D3DBC_CACHE_DIR`
as an optional external override). The repository may contain only LGPL-2.1-or-later
clean-room runner code, `experiments/shader-dumps/README.md`, and synthetic
self-tests.

**R-CORE-SHADER-12.3** For every valid unique D3DBC shader in the batch, Stage 1
must run `decodeD3DBytecodeForTest()` → `lowerD3dbcToSsaIr()` →
`optimizeSsaIr()` → `verifyIr()` → `emitSsaIrToMetallib()` in both
`AirAbiMode::Standalone` and `AirAbiMode::RuntimeDirect` modes, enforce the
fail-closed contract (`!verifyIr.ok` or `!emit.ok` implies empty
`metallibBytes`), record an exact ranked fallback histogram, and Stage 2 must
verify that every emitted `.metallib` loads cleanly via
`[MTLDevice newLibraryWithData:error:]` and resolves its stage entry point
(`air_load_mismatch == 0`).

**R-CORE-SHADER-12.4** Stage 3 must run an offscreen synthetic-input GPU pixel
differential oracle comparing `emitSsaIrToMsl()` (`newLibraryWithSource:`) as
reference against `emitSsaIrToMetallib()` (`newLibraryWithData:`) for every
supported pixel shader, synthesizing a matching gradient companion VS (with both
CCW and CW primitives for `VFace`), shared mipmapped procedural 2D/Cube/3D
textures, multi-seed constants, `RGBA16Float` MRT targets initialized to a
non-trivial finite sentinel for discard-mask detection, and `Depth32Float` when
`oDepth` is written. Write/discard masks must match identically; both-finite
channels must agree within tolerance (`<= 2e-3` abs/rel for `RGBA16Float`,
`<= 1 LSB` under optional `RGBA8Unorm`, `<= 1e-4` for depth); any one-sided
non-finite output (`NaN`/`Inf` on one backend only) must fail the gate.

**R-CORE-SHADER-12.5** Stage 3 must verify every supported vertex shader using a
two-part oracle: (a) a conditioned-MVP affine-constant rasterized MRT-fold GPU
pass matching clip coverage and folded varying outputs between MSL and AIR
while explicitly reporting `gpu_diff_vacuous_clipped` if all fallback seeds
clip identically on both backends (never counting clipped draws as GPU pixel
passes), and (b) a mandatory `dxmt9::ir` software VM vs D3DBC VM output
comparison over synthetic vertex inputs.

**R-CORE-SHADER-12.6** Negative mutation tests in
`dxmt9-shader-air-batch-gate-selftest` must prove that Stage 3 detects injected
arithmetic, discard-mask, depth, or varying regressions and reports structured
failure coordinates.

**R-CORE-SHADER-12.7** The batch runner must emit a structured machine-readable
JSON report (`dxmt9.d3dbc_batch_gate_report.v1`) capturing `bundle_provenance`,
ingest/decode counts, stage breakdown, ranked `fallback_histogram`, GPU
diff/non-finite/vacuous telemetry, and structured `mismatches[]` records.

**R-CORE-SHADER-12.8** An opt-in Stage 4 (`--agx-audit`) must compile paired
MSL and AIR binaries through `dxmt9-agx-archive-compile` and verify via
`subprojects/applegpu` G13 disassembly that AIR exhibits
`air.stack_ops <= msl.stack_ops`, `air.todo_ops <= msl.todo_ops`, non-regressing
`sample_mask`/`zs_emit`, and bounded instruction-count percentiles (`p50`/`p95`).

**R-CORE-SHADER-12.9** A clean-room CI self-test target
(`dxmt9-shader-air-batch-gate-selftest`) must exercise Stages 1–3 on generated
temporary `.bin` dumps without external game assets, and wild promotion of
`DXMT9_SHADER_AIR_BACKEND` must remain blocked until local real-game batch
caches (e.g., 3DMark05/06, SFIV) pass with `air_load_mismatch == 0` and zero
GPU/VM/AGX regressions.

## 13. Unified IrModule Runtime Absorption & Dual Backends

**R-CORE-SHADER-13.1** All remaining D3D9 shader translation semantics and
runtime ABI lowering required for D3D9 runtime execution must be absorbed
into `dxmt9::ir::IrModule` via a pure two-stage pipeline: D3DBC semantic
lowering (`lowerD3dbcToSsaIr` + `verifyIr` + `optimizeSsaIr`)
followed by a dedicated `lowerRuntimeAbi(IrModule&, const ShaderSourceContext&)`
pass producing one verified post-ABI `IrModule` shared by both `emitRuntimeMsl`
and `emitSsaIrToMetallib` ([unified-ir/spec.md](unified-ir/spec.md)).

**R-CORE-SHADER-13.2** `IrModule` (`IrAbiContract` + typed uniform/resource
nodes) must represent `ArgbufHybrid` (`buffer(30)` `ArgbufLayout` with
`[[id(0..3)]]` entries and `vsBank0..7` at `kArgbufVsBankBaseId`) and
`ArgbufResourceArray` (`textures`/`samplers` resource arrays inside
`ArgbufLayout`) identically for both runtime MSL and direct AIR emission.

**R-CORE-SHADER-13.3** `lowerRuntimeAbi` must lower fragment `fog` and
`alphaTest` epilog tails into explicit `IrModule` IR nodes sourced either from
`[[function_constant(1..2)]]` (`dxmt9_fc_alpha_test`, `dxmt9_fc_fog`) or
`FsVolatile` (`buffer(5)`), preserving `stripFogAlphaTestForTileBase`,
`stripAlphaTestForDebug`, `stripFogForDebug`, `halfColorOutputMask`, and
`fragmentlessDepthOnly`.

**R-CORE-SHADER-13.4** `lowerRuntimeAbi` must lower vertex `clipPlanes` into a
single `ClipDistance` (`[[clip_distance]]`) array declaration per Apple7+
Metal constraints, along with `ProgVsFixupConsts` half-pixel fixup,
`isPointPrimitive` point-size clamping, `vsOutLayout` varying trimming, and
explicit `VertexFetchMode::StageIn` vs `VertexFetchMode::RawBufferPull`
(`DrawVolatile` at `buffer(1)`).

**R-CORE-SHADER-13.5** `IrModule` must explicitly encode `SampleKind::Fetch4`,
`x8AlphaOneTextureMask` (static and via `[[function_constant(0)]]`
`dxmt9_fc_x8_mask` / `FsVolatile`), `sampledDepthTextureMask`,
`SamplerLodBias` (`buffer(4)`), `multisampleMaskActive` (`[[sample_mask]]`),
and debug/diagnostic modifiers (`forceTextureWhite*`,
`forceSampledDepthWhite*`, `sanitizeNonFinite`).

**R-CORE-SHADER-13.6** `lowerD3dbcToSsaIr` must support structured `LoopNode`
(`LOOP aL, iN`/`ENDLOOP`, `REP`/`ENDREP`), `aL` loop counter induction `Phi`
nodes, `BREAK`/`BREAKC`/`BREAKP` early exits, two-pass AIR loop `Phi` backedge
resolution, non-recursive decoder-inlined `CALL`/`CALLNZ`/`LABEL`/`RET`
subroutines (fail-closed on recursion), and `SETP` / `p0` predicate execution.

**R-CORE-SHADER-13.7** `lowerD3dbcToSsaIr` must support the complete SM 1.x
shader surface (`vs_1_1` and `ps_1_1..1_4`), including `PHASE`, coissue pair
ordering, SM 1.x source/destination scaling/bias/saturate modifiers, implicit
fragment `r0` epilogue, and all legacy texture opcodes (`TEXCOORD`, `TEXBEM`,
`TEXBEML`, `BEM`, `TEXREG2AR`, `TEXREG2GB`, `TEXREG2RGB`, `TEXM3x2*`,
`TEXM3x3*`, `TEXDP3*`, `TEXDEPTH`).

**R-CORE-SHADER-13.8** The new runtime MSL backend (`emitRuntimeMsl`) must act as
a pure emitter over the post-ABI `IrModule` with zero duplicated tail/ABI logic
and must achieve zero pixel diff across all `ShaderSourceContext` permutations
before cutover.

**R-CORE-SHADER-13.9** `emitSsaIrToMetallib` and `emitRuntimeMsl` must emit
semantically equivalent programs for every supported post-ABI `IrModule` (or
fail closed with explicit `FallbackReason` diagnostics), while keeping pipeline
cache keys backend- and ABI-isolated under `ShaderDualBackendCache.tla`.

**R-CORE-SHADER-13.10** Legacy runtime MSL translators and transitional flags
must not be retired until Waves 1–3 meet all exit
gates (`225/225` corpus diff, `450/450` SFIV batch gate, full `ShaderSourceContext`
ABI differential suite, and wild 3DMark05/06 + SFIV A/B qualification).

---

## 14. Formal Verification Contracts (Domain-Owned)

Per `R-VERIF-41.1`, `specs/d3d9/shader/` owns all shader policy, D3DBC/FFP/SSA
lowering, optimizer soundness, and dual-backend ALU parity formal contracts.
Legacy `R-VERIF-*` IDs are preserved unchanged; all new formal obligations carry
the independent `F-SHADER-*` prefix.

### 14.1 Shader ALU & Address-Rounding Dual-Backend Parity (`F-SHADER-1`, `ShaderAluParitySemantics`)

Traceability: `R-CORE-SHADER-9.*`, `R-CORE-SHADER-10.*`,
`formal/lean/Dxmt9Semantics/ShaderAluParitySemantics.lean`,
`src/dxmt9/shader/generated/dxmt9_shader_semantics_tables.generated.hpp`,
`src/dxmt9/shader/dxmt9_shader_{ssa_lower,ssa_msl,runtime_msl,air_ops}.cpp`.

- **F-SHADER-1.1 (`RCP` zero/overflow clamping parity)**:
  Both MSL emitters and Direct AIR MUST clamp `RCP` overflow to `±FLT_MAX` and
  map `RCP(±0.0) = +FLT_MAX` over `ExtVal`, refuting raw IEEE `1.0f / 0.0f -> +inf`
  (`rcp_zero_and_clamp_msl_air_parity`, `buggy_raw_ieee_rcp_zero_yields_inf_refuted`).
- **F-SHADER-1.2 (`POW(x, 0) = 1.0` guard across MSL and Direct AIR)**:
  Unless `rhs` is a known non-zero constant (or `0.5` lowered to `sqrt(|a|)`),
  both MSL and Direct AIR MUST guard `rhs == 0.0f -> 1.0f`
  (`powExponentNeedsZeroGuard`), preventing `exp2(0 * log2(0)) = NaN`
  (`pow_zero_exponent_is_one_msl_air_parity`,
  `buggy_unprotected_exp2_log2_pow_zero_zero_nan_refuted`).
- **F-SHADER-1.3 (`SGN` `NaN -> 0` ordered-select parity)**:
  Both MSL and Direct AIR MUST lower `SGN` via ordered comparisons
  (`x > 0 -> 1`, `x < 0 -> -1`, `0/NaN -> 0`), refuting raw MSL `sign(NaN) -> NaN`
  (`sgn_ordered_select_msl_air_parity`, `buggy_msl_sign_nan_diverges_refuted`).
- **F-SHADER-1.4 (`vs_1_x` `mov a0` `Floor` vs `vs_2_0+` `mova` `RoundNearest`)**:
  `resolveAddressRoundMode(shaderMajor)` MUST select `AddressRoundMode::Floor`
  for `shaderMajor < 2` and `AddressRoundMode::RoundNearest` for
  `shaderMajor >= 2`, matching all 6 Wine `visual.c:test_mova` oracle witnesses
  (`address_round_mode_vs1_floor_vs2_round`, `buggy_vs1_mov_a0_using_round_refuted`).

### 14.2 Shader Cache Axes, Constant Banks & Dual-Backend Gating (`R-VERIF-16`, `Dxmt9ShaderPolicy`)

- **R-VERIF-16.1 (AIR sampler cache-axis containment and separation)**:
  `boundTextureMask`, `x8AlphaOneTextureMask`, `sampledDepthTextureMask`, and
  `shadowCompareMask` MUST remain subsets of `sampledSamplers`;
  `halfSampleSafeMask` MUST be a subset of `declaredSamplers` and strictly
  disjoint from `sampledDepthTextureMask | shadowCompareMask | fetch4SamplerMask`
  (`half_sample_safe_disjoint`); `legacyTextureTypes[s]` MUST be zero whenever
  `!pixelShaderModel1` or sampler `s` is undeclared.
- **R-VERIF-16.2 (Direct VS constant-bank slot disjointness and upload safety)**:
  The 11 direct VS bank Metal slots (`{21,2,4,29,22..28}`) MUST be pairwise
  distinct and disjoint from fixed slots (`{0,1,3,5,6..20,30}`), form a bijection
  with `[0, 256)` (`vs_direct_bank_slot_disjoint`), and `decideVsBankUpload` /
  `decideVsDirectBankUpload` MUST never skip stale registers or invalid epochs
  (`bank_upload_never_skips_stale`).
- **R-VERIF-16.3 (Dual-backend key isolation and FFP fog gating)**:
  Shader/archive cache keys MUST distinguish `Msl` from `DirectAir`
  (`backend_key_injective`), failed AIR compile MUST fail closed to MSL without
  poisoning the AIR slot, and FFP fog MUST be gated off for `ps_3_0+`
  (`ps3_ffp_fog_always_off`).

### 14.3 Shader Constant, Address-Clamp, ALU & SM3.0 Varying Linkage (`R-VERIF-19`, `ShaderSemantics`)

- **R-VERIF-19.1 (Unbounded `a0.x` & scratch clamping)**: Relative constant
  addressing and scratch indices MUST clamp into `[0, 255]` / valid bounds.
- **R-VERIF-19.2 (Path-independent `def` constant overlay)**: Static and
  flat/banked relative `def` overlays MUST agree identically across all lowering
  paths.
- **R-VERIF-19.3 (`ExtVal` guarded `dxmt9_mul`, `cmp`, `slt`, `sge`, `sat`)**:
  D3D9 `0 * NaN = 0` / `0 * Inf = 0` guarded multiplication and `cmp` (`>= 0`)
  semantics MUST hold identically over `ExtVal`.
- **R-VERIF-19.4 (`FsVolatile` alpha-test & FFP fog canonicalization)**:
  `resolveFragmentAlphaTestMode` and `encodeFogConfig` MUST canonicalize inactive
  states to avoid PSO fanout.
- **R-VERIF-19.5 (Complete `Fin 14 x Fin 16` SM3.0 VS->PS varying linkage)**:
  `classifySm3Varying`, `texcoordLocn`, and `extraVaryingLocn` MUST be injective,
  stay within the `< 30` Metal varying slot budget, stay disjoint from
  `ClipDistance = 31`, and preserve untrimmed inputs.

### 14.4 D3DBC Modifiers, FFP TSS/TexGen, SSA Optimizer, AIR Cache/FP16, FFP Lighting/Fog, Control Flow & Skinning/Points (`R-VERIF-26`–`28`, `31`–`32`, `36`–`37`)

- **R-VERIF-26 (D3DBC Modifiers & Opcodes, `D3dbcSemantics`)**:
  `ps_1_x` `resultShift` reflection, SM1 vs SM2+ `TEXKILL` mask (`.xyz` vs `.xyzw`),
  and `LIT` `sx > 0 && sy > 0` specular guard (`R-VERIF-26.1`–`26.4`).
- **R-VERIF-27 (FFP TSS & TexGen, `FfpSemantics`)**:
  MSL↔Direct AIR parity across all 26 `D3DTOP_*` opcodes, `D3DTA_*` modifier
  precedence, and `TCI_*`/`TTFF_*` divisor bounds (`R-VERIF-27.1`–`27.3`).
- **R-VERIF-28 (SSA Optimizer Soundness, `OptSemantics`)**:
  Demanded-lane/`Swizzle`/`WriteMaskMerge` exact reductions, `provenLowerBoundForLane`
  transfer-function soundness (refuting unguarded `Sqrt`/`Rsq`), and `ExtVal`/`RatQ`
  algebraic peepholes including non-negative-guarded `Pow` strength reduction
  (`R-VERIF-28.1`–`28.3`).
- **R-VERIF-31 (Direct AIR Cache-Key Non-Interference & FP16 Safety, `AirCacheFp16Semantics`)**:
  `StageAirCacheKey` non-interference against `lowerRuntimeAbi` (gating `fogActive`
  strictly by `!fcFogEligible`, never masking under `useFunctionConstants` when
  `!fcFogEligible`; SM3.0 `fogActive` sharing; `boundTextureMask`/`legacyTextureTypes`
  irrelevance) and `normalizeHalfSampleSafeMask` / `normalizeSampledDepthMask`
  idempotence and precision-sensitive sampler exclusion (`R-VERIF-31.1`–`31.2`).
- **R-VERIF-32 (FFP Lighting, Clip Planes & Fog Precedence, `FfpLightingSemantics`)**:
  `COLORVERTEX`+`D3DMCS_*` material routing, `POSITIONT` lighting bypass across MSL
  and Direct AIR, dual clip-plane mask agreement, 6-plane `min` collapse,
  `(ViewProj)^{-T}` covector invariance, closed `FfpFogSelection` (`Table > Vertex >
  Disabled`), spotlight cone `[0, 1]` bounds, and zero-length half-vector guard
  (`R-VERIF-32.1`–`32.3`).
- **R-VERIF-36 (Shader Control Flow, `defi`/`defb` & `IFC`/`BREAKC`, `ShaderControlFlowSemantics`)**:
  `LOOP`/`REP` `[0, 255]` clamping & `aL = init + k * step` termination, `defi`/`defb`
  overlay precedence, 16-bit bool mask round-trip, and MSL↔Direct AIR `ExtVal`
  comparison parity (`BinaryKind::Ne -> kFcmpUne (14)`) (`R-VERIF-36.1`–`36.3`).
- **R-VERIF-37 (FFP Vertex Skinning, Point Sprites & Point Size, `FfpSkinningPointSemantics`)**:
  `D3DVBF_0WEIGHTS (256)` rigid indexed skinning, 4-bone palette upload coverage,
  residual blend-weight partition of unity, bone-index clamping, `D3DPT_POINTLIST`
  point-sprite gating, `POSITIONT` point-scale bypass, exact `POINTSIZE` FourCC
  triggers (`A2M1`/`A2M0`/`INST`/`CENT`/`RESZ=0x7fa05000`), and point-size clamp
  bounds (`R-VERIF-37.1`–`37.2`).

### 14.5 D3DBC Structural Validator & Texture Sampling/Derivative Semantics (`F-SHADER-2`, implemented — F4)

Traceability: `R-CORE-6.*`, `R-CORE-SHADER-9.*`–`13.*`,
`formal/lean/Dxmt9Semantics/D3dbcTexSampleSemantics.lean` (8 core-only theorems),
`src/d3d9/wire/generated/d3d9_shader_validate_tables.generated.hpp`,
`src/dxmt9/shader/generated/dxmt9_shader_semantics_tables.generated.hpp`,
`src/d3d9/pe/d3d9_pe_{shader_bytecode_scan.hpp,device_com_shader_validators.inc.hpp}`,
`src/dxmt9/shader/dxmt9_shader_{ssa_lower,ssa_msl,runtime_msl,air_ops}.cpp`.

- **F-SHADER-2.1 (D3DBC Bytecode Structural Validator Soundness)**:
  The D3DBC structural validator (version token stage/major/minor, SM1 vs SM2+
  instruction token length, `END` termination, register-file index bounds, and
  structured control-flow stack balance for `IF`/`ELSE`/`ENDIF`, `LOOP`/`ENDLOOP`,
  and `REP`/`ENDREP`) MUST be formalized in Lean 4 and reflected into a shared
  pure validator, proving that any accepted bytecode stream decodes without
  out-of-bounds reads or unbalanced block stacks.
- **F-SHADER-2.2 (Texture Sampling Projection, LOD & Bump-Env Parity)**:
  Texture sampling coordinate transforms across `TEX`, `TEXLDP` (projective
  divide `xyz / w` on 2D/3D vs non-projective Cube), `TEXLDL` (explicit LOD in
  `.w`), `TEXLDD` (explicit gradients), and `TEXBEM`/`TEXBEML` (2×2 bump-env
  matrix `(du, dv)` + luminance scale/offset) MUST be proved equivalent across
  MSL and Direct AIR over exact rational/`ExtVal` arithmetic.
- **F-SHADER-2.3 (Screen-Space Derivative `DSX`/`DSY` Sign & Polarity Parity)**:
  `DSX`/`DSY` (`dfdx`/`dfdy`) screen-space derivative signs MUST be proved
  consistent with `CoordSemantics` (`R-VERIF-18`) top-down Metal rasterization
  polarity identically in MSL and Direct AIR. *Exclusions:* Hardware anisotropic
  footprint selection, texture cache filtering, and IEEE ULP bounds remain in
  `shader_runner_dxmt9` and GPU oracle tests.

### 14.6 SSA IR -> Direct AIR Certified Translation Validation (`F-SHADER-3`, implemented)

Traceability: `R-CORE-SHADER-9.*`–`12.*`,
`formal/lean/Dxmt9AirValidator/*.lean`,
`dxmt9-shader-air-validator`,
`src/dxmt9/shader/dxmt9_shader_air_{emitter,ops,trace}.cpp`,
`tests/verification/property/shader_air_certified_validation_spec.cpp`.

- **F-SHADER-3.1 (Full IrLang <-> AirLang Operational Semantics & Certified Validator Soundness)**:
  The Lean 4 validator MUST define independent fuel-bounded operational
  semantics `evalIr` (covering all 25 `InstPayload` variants and 3 terminators)
  and `evalAir` (covering all 17 `AirLlvmBuilder` LLVM opcodes and `air.*`
  intrinsics), parameterized by an arbitrary deterministic `LawfulOracle`
  (`ExtOracle`) and explicit `MathMode` (`Strict` vs `FastMath`). The validator
  MUST prove forward simulation (`validateIrToAir_sound`) and observational
  uniqueness (`validateIrToAir_obs_unique`) so any trace accepted by
  `validateIrToAir` preserves observable outputs and discard semantics across
  every terminating execution. *Exclusions:* LLVM Bitcode v2 bitstream encoding
  (`BitstreamWriter`/`MTLB`), Apple proprietary `AIR -> AGX` lowering,
  IEEE-754 hardware ULP rounding, and MSL C++ frontend parsing.
- **F-SHADER-3.2 (Conditional Discard CFG Expansion & Phi Refinement)**:
  `expandConditionalDiscards` MUST strictly decrease conditional discard count
  (guaranteeing termination), remap `Phi` predecessors (`b -> contBb`, including
  self-loops and multi-discard blocks), and refine `evalIr` identically
  (`expandAllCondDiscards_sound`, `buggy_expandDiscard_missing_phi_remap_refuted`).
- **F-SHADER-3.3 (Demanded-Lane Vector Narrowing & Compact-Index Refinement)**:
  Compacting 4-lane `f32x4`/`boolx4` values under a monotone-closed
  `effectiveLaneMask` via
  `compactLaneIndex(mask, lane) = popcount(mask & ((1 << lane) - 1))` MUST
  preserve every live output lane identically across ALU, `Swizzle`,
  `ExtractLane`, `ConstructVec`, `WriteMaskMerge`, `LoadConstFloat`, and
  reductions (`compactLaneIndex_lt_count`, `packLanes_get_compact`,
  `narrow_*_sound`, `buggy_narrow_wrong_compact_index_refuted`).
- **F-SHADER-3.4 (Live Production Emitter Trace Binding & Negative-Control Refutation)**:
  Production `emitSsaIrToMetallib` MUST remain zero-overhead while exposing pure
  `emitSsaIrToMetallibWithTrace` returning `AirTranslationTrace`.
  `dxmt9-shader-air-validator` MUST certify live traces across SM1/SM2/SM3 VS
  and PS shaders (`Standalone` + `RuntimeDirect`) and MUST reject named AIR
  corruptions (`kFcmpOne` for float `Ne`, wrong narrow lane index, flipped
  `VSelect`, dropped `Discard`, missing strict `RCP(0)` guard, swapped
  `StoreOutput` field, and broken `Phi` predecessor).

### 14.7 Shared SSA Front-End & Runtime MSL Certified Translation Validation (`F-SHADER-4`, implemented)

Traceability: `R-CORE-SHADER-5.*`, `R-CORE-SHADER-9.*`–`12.*`,
`formal/lean/Dxmt9MslValidator/*.lean`,
`dxmt9-shader-msl-validator`,
`src/dxmt9/shader/dxmt9_shader_{ssa_opt,runtime_abi,runtime_msl,msl_trace,msl_validator_client}.cpp`,
`tests/verification/property/shader_msl_certified_validation_spec.cpp`.

- **F-SHADER-4.1 (Structured MSL CFG, Edge-PHI Demotion, Scope Hoisting & `sincos` Fusion)**:
  The Lean 4 validator MUST define independent fuel-bounded operational
  semantics `evalMslProgram` over structured MSL AST nodes (`block`, `ifStmt`,
  `loopStmt`, `breakStmt`, `callStmt`/`callRetStmt` with `retFlag`,
  `returnStmt`), simultaneous `phiCopies`, an explicit lexical scope stack
  enforcing `predeclaredInst`/`blockNested` hoisting, and intra-block
  `sincosPair` fusion (ordered by block position rather than instruction ID).
  It MUST enforce those structured CFG, edge-PHI, scope-hoisting, and
  `sincosPair` invariants via checked validation (`checkMslStmts`), prove
  simultaneous `phiCopies` preservation (`applyPhiCopies_get_preserved`),
  `evalMslProgram` fuel monotonicity and determinism, and
  `validateIrToMsl_{bindings_sound,sound,obs_unique}` against
  `Dxmt9AirValidator.evalIr` / `finalizeIrOutputs`. *Boundary:* Full
  mutual-induction big-step simulation (`evalIrFrom -> evalMslStmts`) across
  arbitrary nested loops/calls is tracked as a future strengthening and is not
  claimed as kernel-proved here.
- **F-SHADER-4.2 (Shared SSA Optimizer & Runtime ABI Lowering Certified Validation)**:
  - `validateIrOpt` (`OPT_TRACE_V1`) MUST certify `optimizeSsaIr` (Pass 1
    constant folding, Pass 2A non-negative-guarded `Pow` strength reduction,
    Pass 2B `Sin`/`Cos` range reduction and `Cmp` offset folding, Pass 2
    dominator CSE and algebraic identities, Pass 3 dead-branch folding and
    single-predecessor `Phi` elimination, Pass 3.5 `Mul+Add/Sub -> Mad`, Pass
    3.75 backward demanded-lane pruning, and Pass 4 DCE + compaction) under an
    explicit `LawfulOptOracle`, proving `validateIrOpt_checks_hold` and
    `validateIrOpt_postIr_deterministic`.
  - `validateRuntimeAbi` (`ABI_TRACE_V1`) MUST certify `lowerRuntimeAbi`
    (`IrAbiContract` mask normalization/disjointness, `RawBufferPull`
    `LoadVertexStream`, `SampleTex` transform precedence, and VS/PS return
    epilogues including alpha-test-before-fog and MRT `half4` color outputs,
    composed with trailing `validateIrOpt`), proving
    `validateRuntimeAbi_checks_hold`.
- **F-SHADER-4.3 (Runtime MSL Expression & Metal ABI Binding Contract Certification)**:
  The Lean 4 validator MUST prove pairwise disjointness of canonical VS and PS
  Metal buffer slots (`vsBufferSlots_pairwise_disjoint`,
  `psBufferSlots_pairwise_disjoint`), `validateMslBindings_sound` (complete
  non-colliding buffer/texture/sampler/tile/function-constant/output
  declarations matching `IrAbiContract`), and D3D9 expression equivalence
  (`RCP` fast `certLowerKind >= 2` vs strict clamp, `POW` half/non-zero/guarded,
  `SGN`, `FloatToInt` already-rounded elision under `LawfulMslOracle`,
  `SampleTex`, banked `LoadConstFloat` + `DEF` overlays, and `VSOut`/`FSOut`
  precision/output contracts). *Exclusions:* Apple MSL compiler frontend
  parsing and `MSL -> AIR -> AGX` compilation, IEEE-754 hardware ULP rounding
  outside stated `LawfulOptOracle` fast-math/algebraic laws, and debug
  early-return override modes (`forceFullscreenVertex`, `forceFragmentColor`,
  `fragmentDebugMode`).
- **F-SHADER-4.4 (Live Trace Hooks, Opt-In Runtime Gate & Negative Controls)**:
  Production `optimizeSsaIr`, `lowerRuntimeAbi`, and `tryEmitRuntimeMsl` MUST
  remain zero-overhead when certification is off while exposing `*WithTrace`
  companions consumed by persistent IPC client `MslValidatorClient` and opt-in
  `DXMT9_CERTIFY_MSL` / `DXMT9_CERTIFY_MSL_VALIDATOR` in
  `dxmt9_pipeline_cache.mm`, corpus runner `--certify-msl`, and
  `dxmt9-shader-air-batch-gate --certify-msl`. The suite MUST prove at least
  12 Lean negative-control theorems and verify at least 10 live C++ trace
  mutations reject with `REJECT`.

### 14.8 D3DBC Decoder & SSA IR Lowering Formal Reflection and Certified Validation (`F-SHADER-5`, implemented)

Traceability: `R-CORE-SHADER-1.*`–`2.*`, `R-CORE-SHADER-9.*`–`12.*`,
`formal/lean/Dxmt9Semantics/D3dbcSemantics.lean`,
`formal/lean/Dxmt9D3dbcValidator/*.lean`,
`dxmt9-shader-d3dbc-validator`,
`src/d3d9/wire/generated/d3d9_shader_validate_tables.generated.hpp`,
`src/dxmt9/shader/generated/dxmt9_shader_semantics_tables.generated.hpp`,
`src/dxmt9/shader/dxmt9_shader_{decoder,ssa_lower,d3dbc_trace,d3dbc_validator_client}.cpp`,
`tests/verification/property/shader_d3dbc_certified_validation_spec.cpp`.

- **F-SHADER-5.1 (Tight-Coupled D3DBC Token & Lowering SSOT Reflection)**:
  Bitfield decoders (`d3dbcDecodeRegisterType`, `d3dbcDecodeRegisterIndex`,
  `d3dbcDecodeSwizzleLane`, `d3dbcDecodeSourceModifier`,
  `d3dbcDecodeDestModifier`, `d3dbcDecodeWriteMask`, `d3dbcHasRelAddrBit`,
  `d3dbcIsScalarBroadcastSwizzle`), version gating
  (`d3dbcDecodeVersionSupported`), total register-kind classification
  (`d3dbcDecodeRegisterKindOrd`), opcode write/texture/matrix tables,
  compare-control mappings, and effective write-mask rules MUST be defined in
  `Dxmt9Semantics.D3dbcSemantics`, proved core-only, kernel-extracted via
  `dxmt9_cpp_fn%` into `d3d9_shader_validate_tables.generated.hpp` and
  `dxmt9_shader_semantics_tables.generated.hpp`, and called directly by
  `dxmt9_shader_decoder.cpp` and `dxmt9_shader_ssa_lower.cpp` with zero drift.
- **F-SHADER-5.2 (Independent Raw D3DBC Decoding & Acyclic Subroutine Inlining Certification)**:
  `Dxmt9D3dbcValidator` MUST independently re-decode raw `u32[]` bytecode
  (`decodeD3dbcWords`, including SM2+ word budget, synthetic +1 relative-address
  handling, `vs_1_1` implicit `a0.x`, `COMMENT`/`PHASE`/`END`, `TEMPFLOAT16` /
  `LABEL` rejection, and `DCL` texture-type / vertex-usage validation) and
  re-run acyclic subroutine inlining (`inlineD3dbcSubroutines`), asserting exact
  equality against the C++ decoder's `ShaderIR`.
- **F-SHADER-5.3 (D3DBC Reference Model & Certified SSA IR Lowering Validation)**:
  `Dxmt9D3dbcValidator` MUST define a skeletal straight-line (`pc+1` step)
  D3D9 reference model `evalD3dbc`, a proved symbolic lowering normalizer
  `normLowerSymS`, and an O(N) anchor-step lockstep validator
  `validateD3dbcToIr` (`LOWER_TRACE_V1`), certifying declarations (`def*`,
  `hasRuntimeConstWrites`, relative-indexed `scratches`, inputs/outputs/samplers),
  per-instruction ALU/tex/modifier/mask/predication/shift/`strictFloatEmulation`
  semantics across all lowered D3DBC opcodes, structured CFG (`IF`/`IFC`,
  `LOOP`/`REP` with `[0, 255]` clamp and complete `dirtyRegs` header `Phi`s,
  `BREAK`/`BREAKC`/`BREAKP`, `CALL`/`CALL_RET`, `RET`, `DEAD_SKIP`), merge
  `Phi` parity, and epilogue `StoreOutput` (including SM 1.x `r0 -> oC0` and
  output saturation), proving `validateD3dbcToIr_decode_exact`,
  `validateD3dbcToIr_decls_sound`, `validateD3dbcToIr_step_lane_sound`,
  `validateD3dbcToIr_checks_hold`, `validateD3dbcToIr_ir_deterministic`, and
  `validateD3dbcToIr_d3dbc_deterministic`. *Boundary:*
  `evalD3dbc` is currently a skeletal `pc+1` reference model rather than a full
  register-machine operational semantics; full mutual-induction big-step
  simulation (`evalD3dbc -> evalIr`) across arbitrary nested loops/calls is
  tracked as a future strengthening, and ground-truth alignment against
  Microsoft D3D9 / `vkd3d-shader` rests on differential VM, GPU, and corpus oracles.
- **F-SHADER-5.4 (Zero-Overhead Trace Hook, Opt-In Runtime Gate & Negative Controls)**:
  Production `lowerD3dbcToSsaIr` MUST remain zero-overhead when certification is
  off while exposing `lowerD3dbcToSsaIrWithTrace` consumed by persistent IPC
  client `D3dbcValidatorClient` and opt-in `DXMT9_CERTIFY_D3DBC` /
  `DXMT9_CERTIFY_D3DBC_VALIDATOR` in `dxmt9_shader_translator.cpp` and
  `dxmt9_pipeline_cache.mm`, corpus runner `--certify-d3dbc`, and
  `dxmt9-shader-air-batch-gate --certify-d3dbc`. The suite MUST prove at least
  14 Lean negative-control theorems and verify at least 12 live C++ mutated
  traces reject with `REJECT`.
