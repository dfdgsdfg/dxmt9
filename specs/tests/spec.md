---
type: "Spec"
title: "Tests Spec"
description: "Tests spec, ownership, ordering, and evidence mapping."
tags: [specs, tests, spec]
---

# Tests Spec

## Evidence selection

[R-TEST-15.1–15.5](requirements.md#evidence-selection-and-regression-coverage)
apply across owners. Start with the observable that could change. The test
boundary determines what runs. A property defines what holds over a domain,
fuzzing chooses inputs, and a temporal property constrains a sequence of
states. One native test can combine these techniques.

| Risk | Minimum observation and example | Additional evidence when applicable |
|---|---|---|
| Value conversion, layout, key or HRESULT helper | Native unit examples for ordinary, boundary and failure results, e.g. `dxmt9-state-draw-transform-spec` | Enumerate a small domain or vary combinations against a formula, equivalence relation or reference |
| Wire or shader parser | Valid packet and a single broken constraint with exact rejection and no published output | Structured mutations such as truncation, overlap and count overflow in `v2_wire_validator`. Use sanitizer evidence for memory safety claims |
| Stateful encoder or recorder | Compare every visible draw, effect prefix and drain with a serial reference, e.g. `dxmt9-direct-wire-encode-spec` | [Refinement and binding](../verification/spec.md#temporal-evidence) for reuse, elision and ordering. Add GPU readback for byte or pixel effects |
| Queue, query, lifetime or WSI protocol | Bounded safety and applicable progress checks plus production transitions, e.g. `dxmt9-pe-query-stall-prop-spec` | Real threading and completion tests for actual synchronization. PE conformance for public polling and reset outcomes |
| GPU output or public D3D9 behavior | Exact readback or declared tolerance via `shader_runner_dxmt9`, or PE HRESULT, state and lifetime checks under Wine | WSI integration or supervised application reproduction for additional process and presentation behavior |
| Excess work or latency | [Deterministic cost search](../verification/spec.md#cost-guided-search) for work counts, [matched timing](../benchmarks/spec.md#comparison-eligibility) for elapsed time | Qualify application effects on the target runtime and scene |

Keep the production transition inside the test. A fake sink records calls
and controlled outcomes. A separate reference computes expectations. For
example, change a binding A → B → A and observe each draw. Final equality
alone misses a stale B draw. For a format table, an exact boundary example
can cover the entire change.

### Generated cases and replay

Use an explicit finite enumeration when practical. For larger histories
start from known examples, select enabled actions, inject defined failures
and vary pending completions at real handoffs. Compare sparse updates with
the equivalent full state or compare against a simple serial implementation.
Keep invalid-wire mutations separate from valid semantic histories.

For a retained campaign, record the target and command, revision and relevant
local changes, toolchain, generator version and options, seed, case and step
bounds, attempted and executed counts, scenario hits and result location.
For example, a RAW test can require both an alias split and a clean read
without a split. Generating a pair of views alone establishes neither.

The [offline drivers](../../tests/ephyra/README.md#build-and-replay) reject
empty runs. The encoder and query drivers enforce observed scenario minima
and use [concrete traces](../../tests/ephyra/src/replay.rs) to rerun the
ordered commands and fault or completion schedule from fresh state.

| Observation | Verdict and verification |
|---|---|
| All declared cases and scenario minima met, every property holds | Pass within the stated bounds. Check the verdict also rejects a run missing a required scenario |
| Property violated | Fail. Save the concrete trace before reduction, replay it in isolation and pin the first divergent effect in a regression |
| Timeout, unavailable backend, harness error or missing coverage | Incomplete. Preserve any earlier violation and the reason execution stopped |
| Deliberately faulty control | Accept only the expected property violation. A different failure or a passing mutant fails the control |

Use [native Meson suites](../../tests/README.md) for permanent guards and
[seeded drivers](../../tests/ephyra/README.md) for optional exploration.
Keep regression evidence separate from the cost of executing the harness.

---

## 0. Unit-First Strategy and Ownership

The test architecture follows DXMT-shaped ownership: each layer owns tests for
the data it transforms, and runtime tests are used only where static inspection
cannot prove the behaviour. Shader, state, and draw correctness should first be
validated by fast native unit tests over stateless transforms.

```mermaid
flowchart LR
    A["Inputs\nD3DBC, D3D9 state, draw call"] --> B["Stateless transform units"]
    B --> C["Shader IR / MSL source"]
    B --> D["CanonicalDrawState / FlatDrawStateView\npipeline keys / bindings"]
    B --> E["Viewport, depth, MRT, sampler descriptors"]

    C --> F["Fast unit assertions"]
    D --> F
    E --> F

    F --> G["Runtime probes only for GPU-visible behaviour"]
    G --> H["orientation, sampler filtering,\ndepth, MRT, render-state interaction"]
```

Primary confidence comes from tests that instantiate plain data inputs and assert
plain data outputs without Metal, Wine, COM, or asynchronous backend scheduling.
These suites should cover:

- D3DBC decode, token classification, register semantics, modifiers, masks, and
  control-flow lowering.
- Shader IR to MSL source generation for programmable and fixed-function paths.
- D3D9 render, texture, sampler, transform, stream, index, shader, constant, and
  render-target state snapshots to immutable production draw inputs:
  `CanonicalDrawState` plus `DrawRunDesc`, and imported `FlatDrawStateView`
  equivalents.
- Stateless key generation for FFP shaders, PSO, depth-stencil state, vertex
  layouts, sampler descriptors, blend/MRT state, and color-write masks.
- Viewport, half-pixel, depth-range, clip-plane, texture-coordinate, and
  semantic-index mapping decisions.

Runtime Metal/readback tests remain necessary, but only for behaviour that source
or descriptor inspection cannot prove: texture orientation as sampled by the GPU,
sampler filtering/addressing, depth writes/tests, MRT routing, alpha/fog/sRGB and
other render-state interactions, synchronization, and WSI presentation.
`shader_runner_dxmt9` probes sit in this runtime category. They are valuable
acceptance evidence for GPU-visible results, but they are not a substitute for
stateless transform suites or deterministic replay instrumentation.

Ownership is therefore:

| Owner | Primary tests | Runtime tests |
|---|---|---|
| Shader translator | D3DBC/IR/MSL stateless unit suites | Readback probes for sampling and shader/render-state interactions |
| Core state and draw builder | State snapshot to canonical draw state/run and key unit suites | Native backend draw/readback smoke for behaviour coupling |
| Metal backend | Descriptor encoding and resource lifecycle unit/sim tests | Metal readback, synchronization, WSI |
| PE D3D9 layer | HRESULT/refcount/state-machine PE conformance | Wine-hosted ABI and window integration |

---

## 0.1 Data-Oriented Replay and Bridge Evidence

DXMT merge compatibility depends on the shape of the data path, not only on the
final pixels. Tests for chunk import, replay planning, queue submission, and PE
bridge dispatch therefore use deterministic observers in addition to runtime
probes.

```mermaid
flowchart LR
    A["PE calls / imported chunk records"] --> B["Packet importer"]
    B --> C["Replay planner / draw-run builder"]
    C --> D["Queue observer or fake backend"]
    D --> E["Ordered event log"]
    D --> F["Seq-id resource pin log"]
    D --> G["Barrier / hazard log"]
    D --> H["Bridge-op count log"]

    E --> I["Native assertions"]
    F --> I
    G --> I
    H --> I
```

The observer is intentionally plain-data oriented. It records command kind,
packet index, draw-run grouping, resource handles, seq IDs, bridge operation
names, and barrier/hazard events. It must not depend on Metal side effects,
wall-clock sleeps, or real window presentation. Runtime `shader_runner` probes
may then verify that selected packets produce expected pixels, but acceptance of
the packet transform itself comes from the deterministic observer log.

Production backend tests must target the same inputs used by the runtime command
path: `CanonicalDrawState` plus `DrawRunDesc` and `DrawUniformPayload`, or
imported `FlatDrawStateView` views created by the packet importer. `fixture::DrawDesc`
remains available only for tests/offline fixtures that need compact expected data;
it must not be used as evidence that the production backend accepts `DrawDesc`
directly.

Required observer assertions:

| Area | Evidence |
|---|---|
| Imported replay order | Exact command-kind sequence, including draw-run boundaries, clear/copy/readback/present, and flush points. |
| Seq-id resource pinning | Resources retained for each imported seq ID and released only after the queue completes that seq ID. |
| Barrier/hazard order | Upload, render, readback, present, and hazard/barrier events appear before dependent use and are not reordered by batching. |
| Allocation-free hot path | A warmed fixed replay sequence performs zero general heap allocations, or only documented bounded scratch growth tested separately. |
| Bridge-op counts | Public PE calls and imported replay inputs emit expected bridge operation names/counts/order, preserving batching. |
| Packet transform coverage | Valid, malformed, truncated, variable-size, resource-bearing, state-delta, hazard-scope, and coalesced draw-run packets all have stateless expected-output cases. |

Allocation checks should run after setup and capacity warm-up. If a path grows a
scratch buffer by design, the test must split the first-growth case from the
steady-state case and assert the maximum retained capacity or allocation count.
`dxmt9-dod-replay-observer-spec` covers warmed queue-slot capacity reuse for the
draw-run SoA path, `dxmt9-bridge-ops-spec` pins the generated bridge opcode
budget/placement for chunk submission, and `dxmt9-allocation-counter-spec`
verifies that real allocation perf counters are emitted and machine-checkable.

The effective replay observer is a single nullable `ReplayObserverSink` copied
into `EncodeContext` and checked once per `encodeChunk` effective stream or
fragment. On the serial path, the enabled observer publishes one resolved
command only after replay-range, DCE/permutation, partition, and fallback
selection, immediately before that selected command's encoder effects. A
selected parallel batch publishes its covered commands in effective order only
after every proof/economics/fallback gate and immediately before the first child
encoder effect. There is no source-wide pre-pass.

Both enabled paths walk the same production resource visitor used by queue
residency marking and pass source/storage identity (including generations), seq
ID, original command ordinal, `MetalCommandKind`, replay category,
barrier/readback flags, and an exact synchronous call-local span of
`ChunkHandleEntry` values. The sink must consume or copy that span before
returning. The disabled path takes one cached null-function branch before any
observer storage, allocation, or resource-visitor work; enabled storage grows
without a fixed-capacity truncation rule.

`dxmt9-encode-session-lifecycle-spec` pins this contract for selected serial
Legacy/Arena streams and fragments. A selected fake/recorded parallel batch has
not yet reached the observer seam in native coverage, so the parallel ordering
clause remains an explicit R-VERIF-7.3 binding gap rather than being inferred
from the serial fixture.

---

## 1. Test Infrastructure: dxmt9 Shader Runner

The runtime shader test infrastructure is a dxmt9-native runner that accepts a
documented `.shader_test` compatible subset inspired by vkd3d's corpus format.
vkd3d remains a corpus/oracle reference; dxmt9 does not implement or link
against vkd3d's runner ABI.

```mermaid
graph TD
    subgraph Corpus["Test corpus"]
        ST["tests/shader_runner/corpus/*.shader_test\n(portable test files)"]
    end

    subgraph Runner["shader_runner_dxmt9"]
        PARSE["Parse .shader_test\n— compile shader\n— set uniforms\n— issue draw quad\n— probe pixels"]
    end

    subgraph References
        D3D9["shader_runner_d3d9\n(Windows oracle)"]
        VK["shader_runner_vulkan\n(Linux reference)"]
    end

    DXMT9["dxmt9 backend\n(native macOS runtime)"]

    ST --> PARSE
    PARSE --> DXMT9
    D3D9 -->|oracle values| ST
    VK -->|reference only| ST
```

`shader_runner_dxmt9` drives the dxmt9 `BackendDevice` interface directly — no Wine,
no D3D9 COM. It is a native macOS executable.

---

## 2. `.shader_test` File Format

Each `.shader_test` file is a self-describing test case. The dxmt9 subset is
documented by the local runner and intentionally mirrors the portable parts of
vkd3d's text format where that helps corpus review.

```
[require]
shader model >= ps_2_0           ; skip if backend does not support this

[pixel shader]
float4 main(float2 uv : TEXCOORD0) : COLOR
{
    return float4(uv.x, uv.y, 0.0, 1.0);
}

[test]
draw quad                        ; full-screen quad with UVs in [0,1]
probe (0,  0)  rgba(0.0, 0.0, 0.0, 1.0) 1    ; (x,y) pixel, ULP tolerance
probe (31, 0)  rgba(1.0, 0.0, 0.0, 1.0) 1
probe (0,  31) rgba(0.0, 1.0, 0.0, 1.0) 1
probe (31, 31) rgba(1.0, 1.0, 0.0, 1.0) 1
```

Key points:
- **`probe (x, y) rgba(...) N`** — compares the pixel at `(x, y)` to the expected
  RGBA value with a tolerance of `N` ULPs per channel (1 ULP in UNORM8 = 1/255).
- **`[pixel shader d3dbc-hex]`** — raw D3DBC bytecode as hex; used when the HLSL
  frontend cannot exercise a specific opcode directly.
- **`[require]`** — the runner skips the test if the backend does not meet the
  constraint (shader model, texture format, etc.).

---

## 3. Oracle Generation

Shader and rendering oracle values feed the test corpus. API conformance tests
use Wine's D3D9 tests as behavioural references. External projects provide
oracles, corpus shape, and structure references; they are not implementation
sources for MIT-owned dxmt9 files unless a separate license review explicitly
approves the import. Neither category is regenerated automatically — updating
an oracle value or expected HRESULT requires code review.

### 3a. vkd3d `shader_runner_d3d9` (SM2/SM3)

Run the `.shader_test` file on a Windows host to produce reference probe values:

```sh
# On Windows (hardware or WARP):
shader_runner_d3d9.exe tests/shader_runner/corpus/sincos.shader_test
# When a probe fails, the runner prints the actual value — copy it as the expected.
```

### 3b. Wine `visual.c` (ps_1_x, FFP, corner cases)

`dlls/d3d9/tests/visual.c` (Wine, LGPL-2.1) contains hardcoded expected D3DCOLOR
values verified against real D3D9 hardware. To create a dxmt9 clean-room test
from this oracle:

1. Locate the Wine test function (e.g., `fog_test`, `alpha_test`, `ps_1_4_test`)
2. Identify the observable D3D9 setup, expected pixels, and tolerance.
3. Re-express the setup using dxmt9-owned test data and control flow. Do not
   copy Wine helper code, control flow, bulk tables, or inline shader strings
   into MIT-owned tests.
4. Convert expected `D3DCOLOR` values (0xAARRGGBB) to float RGBA for the
   `probe` line when the colour is used only as an oracle value:
   ```
   D3DCOLOR 0xff804020  →  probe (x, y) rgba(0.502, 0.251, 0.125, 1.0) 2
   ```
5. Add citation comment: `// behavioral oracle: Wine visual.c:<function_name>`
   and record `license = "LGPL-2.1-or-later"`,
   `source_kind = "behavioral-oracle"`, and
   `license_scope = "external-not-vendored"` in the manifest/provenance. If
   exact Wine literals, shader assembly, or tables are copied, the file must be
   segregated as a third-party fixture rather than treated as MIT-owned dxmt9
   code.

**Oracle sources by category:**

| Category | Oracle source |
|---|---|
| SM2/SM3 arithmetic, texture, flow control | `shader_runner_d3d9` (Windows/WARP) |
| ps_1_1, ps_1_4 | Wine `visual.c` hardcoded colors |
| Fixed-function lighting, fog, texop | `shader_runner_d3d9` or `visual.c` |
| Half-pixel offset, winding order, default pixel texture V orientation | Math derivation plus native readback smoke |
| COM lifetime, D3D9Ex QI, reset, stateblock | Wine `device.c`, `d3d9ex.c`, `stateblock.c` expected HRESULT/refcount behaviour |

---

## 4. `shader_runner_dxmt9` Runtime Harness

The harness owns a dxmt9-native parser/executor for the documented
`.shader_test` compatible subset plus dxmt9-local extensions. It may consume
tests whose shape was validated against vkd3d's corpus format, but it must not
depend on vkd3d's `shader_runner_ops` C ABI or reuse vkd3d runner code.

Internal flow:

```mermaid
sequenceDiagram
    participant R as shader_runner_dxmt9 parser
    participant B as dxmt9 runtime harness

    R->>B: compile_shader(d3dbc bytecode, vs/ps)
    B->>B: dxmt9_winemetal_compile_shader() → ShaderBlob handle

    R->>B: draw(uniforms, textures, quad)
    B->>B: Device::submitDrawRun(DrawRunDesc{...})
    B->>B: BackendDevice::flush()

    R->>B: probe_pixel(x, y, expected, tolerance)
    B->>B: BackendDevice::readbackPixels() → staging
    B->>B: compare pixel[x,y] vs expected ± tolerance
    B-->>R: pass / fail + actual value
```

The backend creates a 64×64 RGBA8 render target for all tests. The draw quad
generates UVs from `[0,1]×[0,1]` across the full target.

### 4.1 Native Coordinate Source Contracts

`dxmt9-core-spec` carries a small native coordinate suite that runs outside Wine
and validates translator/source contracts that are easier to regress than to
notice visually:

- `testProgrammableTextureOrientationSmoke()` creates a 2x2 quadrant texture,
  draws it through a programmable `ps_2_0` `texld` shader on an 8x8 target, and
  reads the result back. The expected quadrants are top-left red, top-right
  green, bottom-left blue, and bottom-right white. A default pixel-shader V flip
  swaps the vertical quadrants and fails the test.
- Pixel shader source-contract tests run both with and without
  `DXMT9_DEBUG_FORCE_PIXEL_V_FLIP`. The default source must preserve D3D texture
  V, while the debug run must visibly emit the forced `1.0f - v` transform.
- Vertex shader source-contract tests use `DXMT9_DEBUG_FLIP_VERTEX_Y` separately
  and assert that vertex clip-space Y debugging does not imply a pixel sampler
  V flip.

The debug-source variants run as separate Meson tests with
`DXMT9_CORE_SPEC_SOURCE_CONTRACT_ONLY=1` so they validate generated shader text
without depending on a Metal render/readback path:
`dxmt9-core-spec-pixel-vflip-contract` sets
`DXMT9_DEBUG_FORCE_PIXEL_V_FLIP=1`, and
`dxmt9-core-spec-vertex-yflip-contract` sets `DXMT9_DEBUG_FLIP_VERTEX_Y=1`.

### 4.2 Extended Probe Layer

The dxmt9 `.shader_test` compatible subset remains the base corpus format.
dxmt9-specific coverage that needs richer setup is expressed through a local
extended probe layer owned by `shader_runner_dxmt9`. The extension is used for
texture setup, vertex output geometry probes, and render-state interaction
probes that cannot be represented cleanly in the shared upstream corpus.
It is not the primary proof mechanism for shader/state/draw transforms; those
belong in the stateless unit suites described in section 0.

```mermaid
flowchart TD
    A["shader_runner_dxmt9 extension"] --> B["Texture Setup DSL"]
    A --> C["VS Geometry Probe"]
    A --> D["Render State Interaction Probe"]

    B --> B1["2x2 / 4x4 texture"]
    B --> B2["mip levels"]
    B --> B3["sampler state"]
    B --> B4["texld / texldl / dependent read"]

    C --> C1["POSITION output"]
    C --> C2["TEXCOORD output"]
    C --> C3["COLOR output"]
    C --> C4["viewport / clip-space orientation"]
    C --> C5["half-pixel edge masks"]

    D --> D1["alpha test"]
    D --> D2["oDepth"]
    D --> D3["MRT"]
    D --> D4["fog / color write / sRGB"]

    B --> E["actual pixel readback"]
    C --> E
    D --> E
```

The extension is declarative: test files describe resources, render states,
shader bytecode or HLSL snippets, draw geometry, and expected probe pixels. The
runner translates that into backend calls, renders into an offscreen target,
performs readback, and compares the actual pixels. Generated shader source is
not a pass criterion for these probes; source and descriptor expectations belong
in fast transform unit tests. Extended probes are reserved for GPU-visible
behaviour such as orientation, sampler filtering/addressing, depth, MRT routing,
and combined render-state effects.

Current implemented command subset:

- `dxmt9-texture <id> <width> <height> A8R8G8B8 <texel...>` creates a named
  A8R8G8B8 2D managed texture and uploads row-major named texels.
- `dxmt9-texture-mip <id> <level> <width> <height> A8R8G8B8 <texel...>` adds
  an explicit mip level for a named texture; dimensions must match the level-0
  mip chain.
- `dxmt9-sampler <stage> address_u=<mode> address_v=<mode>
  min_filter=<filter> mag_filter=<filter> mip_filter=<filter>` applies sampler
  state for the stage.
- `dxmt9-bind-texture <stage> <id>` binds a named texture to a sampler stage.
- `dxmt9-render-target <slot> A8R8G8B8` creates and binds an extra 64x64 render
  target for MRT probes.
- `probe-rt <slot> (x, y) rgba(...) N` reads a specific render target slot.
- `dxmt9-viewport <x> <y> <width> <height>` applies a viewport before the draw.
- `dxmt9-draw-textured-quad` renders an XYZRHW textured quad over the 64x64
  offscreen target and validates results through normal `probe` readback.
- `dxmt9-draw-vs-color-triangle` renders a programmable vertex-shader triangle
  with explicit POSITION and COLOR inputs and validates rasterized pixels.
- `dxmt9-render-state color_write=<mask>` applies a color-write mask such as
  `green`, `rgb`, or `rgba`.
- `dxmt9-draw-solid-quad` renders a full-target XYZRHW quad for render-state
  interaction probes.

The first implemented runtime probes are:

- `tests/shader_runner/corpus/texture/dxmt9_texture_2x2.shader_test` validates top-left
  / top-right / bottom-left / bottom-right texture orientation through real
  rendering.
- `tests/shader_runner/corpus/texture/dxmt9_dependent_texture_read.shader_test`
  validates a dependent `texld` path where the first sample supplies UVs for a
  second sample and the final result is checked by readback.
- `tests/shader_runner/corpus/texture/dxmt9_mip_texldl_readback.shader_test`
  validates explicit mip-level sampling through `texldl` and framebuffer
  readback.
- `tests/shader_runner/corpus/vs_specific/dxmt9_vs_color_triangle.shader_test`
  validates that programmable vertex POSITION and COLOR outputs affect
  rasterization and framebuffer color.
- `tests/shader_runner/corpus/viewport/dxmt9_viewport_vs_triangle.shader_test`
  validates that a bounded viewport changes the rasterized geometry mask through
  framebuffer readback.
- `tests/shader_runner/corpus/viewport/dxmt9_viewport_nonzero_origin.shader_test`
  validates the same geometry mask with a nonzero viewport origin.
- `tests/shader_runner/corpus/viewport/dxmt9_half_pixel_solid_rect.shader_test`
  validates half-pixel edge coverage with a fractional XYZRHW rectangle.
- `tests/shader_runner/corpus/render_state/dxmt9_color_write_mask.shader_test`
  validates `RS_COLOR_WRITE_ENABLE` through framebuffer readback.
- `tests/shader_runner/corpus/render_state/dxmt9_color_write_rgb_preserves_alpha.shader_test`
  validates that RGB color-write masks update RGB channels while preserving the
  cleared alpha channel.
- `tests/shader_runner/corpus/render_state/dxmt9_mrt_color_outputs.shader_test`
  validates programmable `oC0` / `oC1` color routing into separate render
  targets through per-RT readback.
- `tests/shader_runner/corpus/render_state/dxmt9_alpha_test_readback.shader_test`
  is intentionally tracked as `status = "failing"` in the manifest: the
  generated programmable pixel shader contains alpha-test discard code, but the
  current readback output still shows the fragment surviving.

`oDepth`, fog, and sRGB render-state probes remain future extension points.
Alpha-test readback has a checked-in failing probe and should move to `passing`
only after the runtime discard behaviour is fixed.

**Texture setup DSL:**

```toml
[[texture]]
slot = 0
size = [2, 2]
format = "A8R8G8B8"
mip0 = [
  ["red", "green"],
  ["blue", "white"],
]

[sampler.0]
address_u = "clamp"
address_v = "clamp"
min_filter = "point"
mag_filter = "point"
mip_filter = "point"
```

The same schema may define 4x4 textures, additional mip levels, filter/address
state, and LOD bias. Current runtime shader paths include `texld`, dependent
`texld`, and explicit `texldl` mip readback.

**VS geometry probes** render small geometry masks that prove vertex shader
outputs were consumed correctly. Current runtime coverage includes `POSITION`,
`COLOR`, a bounded viewport mask, a nonzero viewport origin mask, and a
half-pixel edge mask. Required future probes cover `TEXCOORD`, secondary color,
and clip-space orientation.

**Render-state interaction probes** combine shader output with D3D9 render
state. Passing runtime probes cover color-write masks. Alpha test is represented
by a failing readback probe until the discard path is fixed. Required future
probes cover `oDepth`, fog, and sRGB write/sampling state. MRT color output
routing is covered by per-target readback. Every probe verifies the final
framebuffer through readback.

---

## 5. Comparison Criteria

| Category | Method | Tolerance |
|---|---|---|
| Shader arithmetic | ULP per channel (UNORM8) | 1 ULP (≤ 1/255) |
| Fixed-function lighting | ULP per channel | 2 ULP |
| Transcendentals (SINCOS, LOG, EXP) | ULP per channel | 2 ULP |
| Texture sampling (bilinear) | ULP per channel | 2 ULP |
| Rasterization coverage | Exact pixel mask | 0 |
| Depth buffer | Float absolute | ≤ 1e-5 |

These tolerances match those used in the vkd3d `shader_runner` D3D9 backend and
Wine `visual.c` (`max_diff = 1` or `2` per channel).

---

## 6. Opcode Coverage Workflow

For each missing opcode in the unified translator (`lowerD3dbcToSsaIr()` / `emitRuntimeMsl()`):

1. Write a `.shader_test` in `tests/shader_runner/corpus/<opcode>.shader_test`
2. Run on `shader_runner_d3d9` (Windows) to generate oracle `probe` values
3. Commit the `.shader_test` with the oracle values — test is now **failing** on dxmt9
4. Implement the opcode in `lowerD3dbcToSsaIr()` (`dxmt9_shader_ssa_ir.cpp`) and backend emitters (`emitRuntimeMsl()` / `emitSsaIrToMetallib()`)
5. Run `meson test` — test must pass before the opcode is marked ✅ in `gap.md`

---

## 7. Fixed-Function Coverage Matrix

Each cell is one `.shader_test` (or `visual.c`-derived test). Updated as tests pass.

| Feature | vs_ffp | ps_ffp |
|---|---|---|
| No lighting, no texture | ✗ | ✗ |
| Directional light, diffuse | ✗ | — |
| Point light + attenuation | ✗ | — |
| Spot light | ✗ | — |
| 8 mixed lights | ✗ | — |
| Specular | ✗ | — |
| Fog LINEAR vertex | ✗ | ✗ |
| Fog EXP pixel | ✗ | ✗ |
| TEXOP MODULATE | — | ✗ |
| TEXOP ADD | — | ✗ |
| TEXOP ADDSIGNED | — | ✗ |
| TEXOP DOTPRODUCT3 | — | ✗ |
| TEXOP BUMPENVMAP | — | ✗ |
| Alpha test LESS | — | ✗ |
| Alpha test GREATEREQUAL | — | ✗ |
| TexCoordGen SPHEREMAP | ✗ | — |
| Texture transform PROJECTED | ✗ | ✗ |

(✗ = not yet passing; — = not applicable to that stage)

---

## 8. WSI Integration Test

The WSI test (`tests/integration/wsi_present/`) is architecturally distinct from the rest
of the test suite: it is a cross-compiled Win32 PE executable that exercises
the full presentation stack end-to-end under Wine, including:

- `d3d9.dll` PE wrapper (COM entry points)
- `winemetal_dxmt9.dll` PE bridge/service module (Wine-visible thunk layer)
- `winemetal_dxmt9.so` unix-side Metal backend
- Legacy `macdrv_get_cocoa_view` or Heroic `macdrv_functions` HWND→Cocoa resolution
- `WineWindow -> contentView -> WineMetalView -> CAMetalLayer` fallback on Heroic Wine 11.5
- Metal `nextDrawable` + `presentDrawable` on a real `CAMetalLayer`

```mermaid
sequenceDiagram
    participant App as wsi_present_x64.exe
    participant D3D as d3d9.dll (PE)
    participant Bridge as winemetal_dxmt9.dll (PE bridge)
    participant Unix as winemetal_dxmt9.so
    participant Wine as winemac.drv

    App->>D3D: Direct3DCreate9()
    D3D->>Bridge: dxmt9c_factory_create()
    Bridge->>Unix: wine unix-call
    App->>D3D: CreateDevice(hwnd, ...)
    D3D->>Bridge: dxmt9c_factory_create_device(hwnd, ...)
    Bridge->>Unix: wine unix-call
    App->>D3D: Present()
    D3D->>Bridge: dxmt9c_device_present()
    Bridge->>Unix: wine unix-call
    Note over Unix: encodePresent: lookupLayerHandle(hwnd) → nil
    Unix->>Wine: resolve `macdrv_get_cocoa_view` or `macdrv_functions`
    Wine-->>Unix: NSView* or WineWindow*
    Note over Unix: WineWindow -> contentView -> createMetalView -> getMetalLayer
    Unix->>Unix: [layer nextDrawable] + present
```

### Build

```sh
PATH=~/llvm-mingw/bin:$PATH
x86_64-w64-mingw32-clang++ -o build/wsi_present/wsi_present_x64.exe \
    tests/integration/wsi_present/main.cpp -ld3d9 -luser32 -lgdi32
```

The resulting `wsi_present_x64.exe` is a generated build artifact. Source
control should keep the test source and Meson/build rules, not PE binaries,
unless a temporary compatibility artifact is explicitly documented during a
layout migration.

### Run

```sh
# Build-time Wine toolchain root must provide winebuild, libwinecrt0.a,
# libntdll.a, libdbghelp.a, winemac.so, and ntdll.so.
meson setup build-win32-x64-builtin \
  --cross-file cross/x86_64-windows.ini \
  -Dwine_builtin_dll=true \
  -Dwine_install_path=<wine-toolchain-root>
meson compile -C build-win32-x64-builtin

meson setup build-x86_64-builtin \
  --native-file cross/x86_64-macos.ini \
  -Dwine_install_path=<wine-toolchain-root>
meson compile -C build-x86_64-builtin

cp build-win32-x64-builtin/src/win32/d3d9.dll ~/.wine/drive_c/windows/system32/d3d9.dll
cp build-win32-x64-builtin/src/winemetal/winemetal_dxmt9.dll \
  <wine-root>/lib/wine/x86_64-windows/winemetal_dxmt9.dll
cp build-x86_64-builtin/src/winemetal/unix/winemetal_dxmt9.so \
  <wine-root>/lib/wine/x86_64-unix/winemetal_dxmt9.so
WINEDLLOVERRIDES="d3d9,winemetal_dxmt9=n,b" wine build/wsi_present/wsi_present_x64.exe
```

Requires a recent Wine64-capable build on macOS plus a Wine toolchain install
tree for the builtin bridge build. Heroic Wine 11.5 is the currently verified
host. The test is **not** part of `meson test` because it cannot run without
Wine.

### What is NOT tested by this path

| Scenario | Covered by |
|---|---|
| Metal shader correctness | `dxmt9-shader-corpus` |
| Device state, draw calls | `dxmt9-core-spec` |
| Present with null window (no WSI) | `dxmt9-core-spec` R-TEST-6.1 |
| x86_64 PE DLL loading | `wsi_present_x64.exe` under Wine64 |
| PE bridge ↔ unix module dispatch | `wsi_present_x64.exe` under Wine64 |
| WSI resolution (`macdrv_get_cocoa_view` or `macdrv_functions`) | `wsi_present_x64.exe` under Wine |
| Visual frame output | Manual observation |

---

## 9. Wine-Derived D3D9 API Conformance Harness

The conformance harness is a set of small PE executables compiled with
llvm-mingw and run under Wine. Unlike `dxmt9-core-spec`, these tests exercise
the real exported `d3d9.dll` ABI, COM vtables, Wine DLL search behaviour, and
the PE bridge path. Wine's D3D9 tests supply the Windows D3D9 API behaviour
oracle; dxmt9 still keeps the DXMT-compatible `winemetal` architecture and
clean-room local test implementations.

```mermaid
sequenceDiagram
    participant Test as d3d9_conformance_*.exe
    participant D3D as d3d9.dll
    participant Bridge as winemetal_dxmt9.dll
    participant Unix as winemetal_dxmt9.so

    Test->>D3D: Direct3DCreate9 / Direct3DCreate9Ex
    Test->>D3D: COM calls under test
    D3D->>Bridge: coarse factory/device/resource calls
    Bridge->>Unix: Wine unix-call
    Unix-->>Bridge: HRESULTs / handles / present status
    D3D-->>Test: HRESULTs, COM refs, returned interfaces
```

### Porting Rules

- Keep each executable focused. Factory/Ex, resource wrappers, queries,
  stateblock, reset/lost-device, window/cursor, and auxiliary-export coverage
  are separate test programs so failures identify the implementation area.
- Re-express Wine-observed behaviour in local test code. Do not copy Wine
  helper code, control flow, bulk tables, inline source blobs, or test harness
  structure into MIT-owned dxmt9 tests.
- Preserve expected HRESULTs, refcount probes, and comments explaining unusual
  D3D9 quirks as behavioural oracle data with explicit provenance.
- Skip Wine cases whose only expected result is a Windows access violation on
  invalid pointers; dxmt9 tests should assert the specified clean-failure path
  instead.
- For object creation failures, assert both the returned `HRESULT` and that the
  out pointer remains `NULL` or unchanged according to the Windows
  D3D9-compatible rule validated by the Wine behavioural oracle.
- Prefer one local test function per Wine source function anchor. When a Wine
  function is too broad, split it into named cases but preserve the Wine
  function anchor in each case's provenance.
- Add a provenance header near each clean-room conformance case:

```c
/* [provenance]
 * source: wine/dlls/d3d9/tests/d3d9ex.c:test_qi_base_to_ex
 * source_kind: behavioral-oracle
 * license: LGPL-2.1-or-later
 * license_scope: external-not-vendored
 * upstream-commit: 6e073d28dee3af7f4c965daec94644e0f9f92727
 * oracle: Windows D3D9 behaviour captured by Wine D3D9 tests
 */
```

### Required Executables

| Executable | Wine source anchors | Primary checks |
|---|---|---|
| `d3d9_exports_x64.exe` | `d3d9.spec`, `d3d9_main.c` | export table compatibility, `D3DPERF_*` no-op return behaviour, loader-safe auxiliary stubs |
| `d3d9_factory_ex_x64.exe` | `d3d9ex.c` QI/display/LUID tests | base vs Ex QI, Ex-created normal devices, display-mode filters |
| `d3d9_factory_validation_x64.exe` | `directx.c`, `device.c:test_check_device_format`, display-mode tests | `CheckDeviceType`, `CheckDeviceFormat`, `CheckDeviceFormatConversion`, multisample quality-level writes, invalid enum/devtype return-code parity |
| `d3d9_device_lifetime_x64.exe` | `device.c` refcount/private-data/scene tests | public COM refcounts, `Get*` AddRef, scene transitions, private data |
| `d3d9_queries_x64.exe` | `device.c:test_query_support`, `test_occlusion_query`, `test_timestamp_query` | support probes, invalid query enums, `GetDataSize`, pre-issue data writes, short-buffer handling, flush behaviour |
| `d3d9_resources_x64.exe` | `device.c` resource wrapper tests | `GetContainer`, `GetLevelDesc`, lock/unlock invalid cases, block-compressed alignment, `GetDC`, LOD, autogen mipmaps, `D3DFMT_UNKNOWN` |
| `d3d9_stateblock_x64.exe` | `stateblock.c` create/capture/apply tests | `D3DSBT_*` masks, recording invalid calls, apply/capture quirks |
| `d3d9_present_params_x64.exe` | `device.c` swapchain-desc validation, reset tests | invalid swap effects, back-buffer counts, intervals, and `CreateDeviceEx`/`ResetEx` fullscreen-mode matching |
| `d3d9_shared_handle_x64.exe` | `device.c:test_shared_handle`, `d3d9ex.c:test_user_memory`, resource creation paths | non-Ex `E_NOTIMPL`, Ex pool/resource-class errors, user-memory lock pointer/pitch cases, and no silent handle ignore |
| `d3d9_reset_lost_x64.exe` | `device.c` / `d3d9ex.c` reset tests | base vs Ex cooperative-level behaviour, default-pool invalidation, exact failure HRESULTs |
| `d3d9_window_cursor_x64.exe` | `device.c` / `d3d9ex.c` window and cursor tests | cursor API return values, clipping, window ownership, wndproc transitions, fullscreen/windowed style changes, destroyed-window handling |
| `d3d9_device_misc_x64.exe` | `device.c` creation-flag and utility tests | `GetDirect3D`, `GetCreationParameters`, `ValidateDevice`, raster status, dialog-box mode, FPU preserve, multithreaded and no-window-changes flags |
| `d3d9_auxiliary_x64.exe` | `d3d9.spec`, `d3d9_main.c`, `device.c:test_shader_validator`, `test_d3d9on12` | shader-validator stub calls, `D3DPERF_*`, `DebugSetMute`, `Direct3DCreate9On12`, query-safe D3D9On12 failure |
| `d3d9_recorder_fault_{x64,x86}.exe` | dxmt9 PE recorder fault contract | one-selector clean-room reachability for CapacityPre, unique retain rollback, bridge pre retry, bridge-entered fail-stop, active-capture disposition/throw, Reset recovery, and teardown accounting; unknown selectors fail and capture setup reports SKIP |

The same source layout may also build x86 PE binaries when the configured Wine
runtime supports WoW64.

### Conformance Manifest

`tests/conformance/d3d9/MANIFEST.toml` is the source of truth for Wine-oracle
API conformance coverage. It is separate from the shader corpus manifest
because these tests are PE executables, not `.shader_test` files.

```toml
[[case]]
executable = "d3d9_exports_x64.exe"
source_file = "d3d9_exports.cpp"
function   = "export_smoke_and_perf_noops"
source     = "wine/dlls/d3d9/d3d9.spec,wine/dlls/d3d9/d3d9_main.c"
source_kind = "behavioral-oracle"
license    = "LGPL-2.1-or-later"
license_scope = "external-not-vendored"
upstream_commit = "6e073d28dee3af7f4c965daec94644e0f9f92727"
lanes      = ["app-local", "builtin"]
arches     = ["x64", "x86"]
area       = "exports"
owner      = "pe/exports"
requirements = ["R-TEST-12.9", "R-TEST-12.15"]
acceptance = ["all required D3D9 exports are present"]
status     = "partial"

[[case.evidence]]
lane = "app-local"
arch = "x64"
status = "passing"
source = "specs/tests/gap.md"
summary = "Focused x64 app-local runtime evidence passes; builtin and x86 evidence remain unrecorded."
```

The manifest must be updated with every added, renamed, split, skipped, or
passing conformance case. `scaffolded` means no current Wine runtime evidence is
recorded, `partial` means at least one lane/architecture has evidence but the
declared matrix is incomplete, `failing` must name failing lane evidence, and
`passing` requires passing evidence for every declared lane/architecture. A
skipped case must record why it is not a dxmt9 target, for example crash-only
invalid-pointer behaviour or a Windows-only window-manager message sequence.

`scripts/check/check_d3d9_conformance_manifest.sh` validates that every manifest entry
has the required fields, valid lane / architecture / status values, R-TEST-12
anchors, `source_kind`, `license`, `license_scope`, a 40-character Wine upstream
commit, lane/architecture evidence consistency, no duplicate executable/function
pairs, and a local source/function match for scaffolded cases. It is wired into `meson test` as
`dxmt9-d3d9-conformance-manifest-check`.

### Full-Support Promotion

Wine-oracle conformance is supported only to the degree recorded by the
manifest. A local PE executable, a scaffolded case, or a single passing lane is
not full support. Full support means every declared case has passing evidence
for every declared deployment lane and architecture.

```mermaid
flowchart TD
    A["Wine behavioural oracle\nexternal, not vendored"] --> B["dxmt9 clean-room PE case"]
    B --> C["MANIFEST.toml case\nsource_kind + license_scope + lanes + arches"]
    C --> D["Run app-local/builtin\nx64 and x86/WoW64 as declared"]
    D --> E{"Runtime evidence"}
    E -->|no evidence| S["scaffolded\nrun first lane"]
    E -->|failing lane| F["failing\nfix implementation"]
    E -->|some passing lanes| P["partial\nexpand evidence matrix"]
    E -->|all declared lanes pass| G["passing\nfull-support candidate"]
    F --> D
    S --> D
    P --> D
```

`scripts/check/check_d3d9_conformance_status.py` reads the manifest and reports the current
support state as text, Markdown, or Mermaid. The default Meson target
`dxmt9-d3d9-conformance-status-report` is a parse/report smoke test. The
release or merge-readiness gate is explicit:

```sh
scripts/check/check_d3d9_conformance_status.py --fail-if-full-support-missing
```

That command is expected to fail until all manifest entries are `passing`.
Current status snapshots and failure groups belong in `specs/tests/gap.md`; the
manifest remains the source of truth.

### Run

```sh
# App-local lane example.
mkdir -p build/conformance-stage
cp build-win32-x64/src/win32/d3d9.dll build/conformance-stage/
cp build-win32-x64/src/winemetal/winemetal_dxmt9.dll build/conformance-stage/
cp build-x86_64/src/winemetal/unix/winemetal_dxmt9.so build/conformance-stage/
# Copy every PE runtime dependency listed in the selected deploy manifest variant,
# unless this is a statically linked app-local package with an empty dependency list.
for dep in libc++.dll libunwind.dll; do
  if [ -f "build-win32-x64/src/win32/$dep" ]; then
    cp "build-win32-x64/src/win32/$dep" build/conformance-stage/
  fi
done
cp tests/conformance/d3d9/d3d9_*_x64.exe build/conformance-stage/
(cd build/conformance-stage && \
  WINEDLLOVERRIDES="d3d9,winemetal_dxmt9=n,b" \
  DXMT9_WINEMETAL_SO="$PWD/winemetal_dxmt9.so" \
  DYLD_LIBRARY_PATH="<wine-root>/lib/wine/x86_64-unix${DYLD_LIBRARY_PATH:+:$DYLD_LIBRARY_PATH}" \
  wine d3d9_factory_ex_x64.exe)
```

For the builtin lane, install `d3d9.dll`, `winemetal_dxmt9.dll`, and `winemetal_dxmt9.so`
with the deployment helper, then run the same PE executables with
`WINEDLLOVERRIDES="d3d9,winemetal_dxmt9=n,b"` as described in the deployment spec.

---

## 10. File Layout and Ownership Boundaries

The `tests/` tree is organized by execution boundary and ownership, not by file
extension. Native stateless suites, runtime shader probes, Wine PE conformance,
and WSI integration must stay in separate directories so a green result in one
boundary cannot be mistaken for coverage in another.

Target layout:

```text
tests/
├── native/
│   ├── smoke/               dxmt9-smoke bootstrap check
│   ├── support/             Shared native test fixtures (dxmt9_native_test_support, no main())
│   ├── pe/                  PE COM surface, recorder, StateBlock, handle/upload rings
│   ├── bridge/              Canonical wire schema/validation/encoding + PE/unix C ABI dispatch
│   ├── core/                D3D9 format/caps/core state snapshots
│   ├── shader/              D3DBC decoder, IR, AIR/MSL translation, AGX audits
│   ├── resources/           Resource pool, MTLHeap, lifetime/hazard FSM, upload rings
│   ├── pipeline/            Pipeline keys, async MTL4Compiler, PSO archive cache
│   ├── present/             Presenter, CAMetalLayer swapchain policy
│   ├── metal/               Metal 4 DirectWire encoder, TBDR pass lowering, GPU readback oracles
│   └── observability/       Perfetto tracing, query/diagnostic observers, perf counters
├── ephyra/                  Seeded Rust drivers and LLVM coverage C ABI adapters
├── scripts/                 Python harness unit tests (test_<subject>.py) & tests/scripts/meson.build
├── shader_runner/
│   ├── shader_runner_dxmt9.cpp
│   └── corpus/
│       ├── MANIFEST.toml
│       └── <category>/
├── conformance/
│   └── d3d9/
│       ├── MANIFEST.toml
│       ├── meson.build
│       └── d3d9_*.{c,cpp}
├── integration/
│   ├── wsi_present/
│   └── tracing/
├── fixtures/
│   └── corpus_sync/
└── meson.build              Shared deps/inc setup & subdir() router (registers root shader-runner cases)
```

Boundary ownership:

| Directory | Boundary | Evidence owned |
|---|---|---|
| `tests/native/{pe,bridge}/` | Pure C++ host (zero Metal/Apple framework imports); `pe/` keeps `src/dxmt9/` & `src/d3d9/{core,provider}/` excluded | PE recorder/StateBlock/upload ring contracts, C ABI bridge/wire layout & validation |
| `tests/native/core/` | Pure C++ D3D9 core/format/state (zero Apple/Metal framework imports) | device caps, format tables, state-draw transforms |
| `tests/native/shader/` | Pure C++ D3DBC/IR/MSL transforms (`.cpp`) + Darwin GPU AIR/AGX validation (`.mm`) | D3DBC decode, IR/MSL/AIR generation, source contracts, AGX binary checks |
| `tests/native/{resources,pipeline,present}/` | Unix domain semantics (free of PE includes); GPU specs in `.mm` | MTLHeap pooling, hazard/lifetime FSM, pipeline keys, PSO cache, WSI/present policy |
| `tests/native/metal/` | Metal 4 backend & GPU readback specs (`.mm` for GPU or `.cpp` for CPU encoder/queue/state) | DirectWire encoder, TBDR/pass lowering, barriers, GPU readback oracles |
| `tests/native/observability/` | Perfetto tracing, query observers, and perf counter specs | session lifecycle, GPU retirement, snapshot/diagnostic stores |
| `tests/native/support/` & `smoke/` | Shared fixtures (no `main()`) / smoke bootstrap | reusable test helpers and `dxmt9-smoke` |
| `tests/scripts/` | Python unit specs (`test_*.py`) + static/manifest audit wiring | runner, perf/tracing/retention analyzer, PE ABI/codegen/style audit specs |
| `tests/ephyra/` | Opt-in Rust drivers and native C ABI adapters | DirectWire/state/lifetime differential and property checks |
| `tests/shader_runner/` | Native macOS runtime readback harness | `.shader_test` corpus, dxmt9-local extended probes, framebuffer readback evidence |
| `tests/conformance/d3d9/` | Windows PE binaries under Wine | Wine-oracle D3D9 ABI, HRESULT, COM lifetime, state-machine compatibility |
| `tests/integration/{wsi_present,tracing}/` | Wine + WSI / live Perfetto trace smoke (`-I` via build flags, no `../` includes) | HWND-to-Metal-layer presentation & closed-window tracing capture |
| `tests/fixtures/` | Static test data | local fixtures only; no executable test ownership |

All `test()` declarations apply 2-axis `suite: ['<domain>', '<tier>']` tags (`<tier>` in `cpu`, `gpu`, `audits`, `scripts`; shader-corpus keeps `shader-corpus`/`shader-corpus-direct-wire`), and `scripts/check/audit_code_style.py` rejects relative `../` includes, domain-boundary crossings, or unregistered native `*_spec` / Python `test_*.py` files.

### Target verification boundary alignment (`R-VERIF-41.4`)

Under the first-class formal verification topology (`R-VERIF-41`,
[verification/spec.md](../verification/spec.md#first-class-verification-architecture-r-verif-41)):

- `tests/native/<domain>/` remains domain-centric, mirroring `src/` 1:1 for
  traditional unit specs, single-domain property-based tests
  (`*_prop_spec.cpp`), and domain GPU oracle specs (`*_gpu_spec.mm`).
- Cross-cutting formal-bound verification and test-input generation split into
  four pillars under `tests/verification/`:
  - `tests/verification/generators/` — formal-derived property, trace,
    schedule, and mutation input generators; `Dxmt9Reduction`-aligned
    shrinkers; canonical `dxmt9-v1` replay format; scenario-hit coverage
    matrices; and workload profiles/provenance (currently split across
    `tests/ephyra/`, `scripts/run_suites/*workloads*.py`, and
    `agents/skills/workload-hunt/assets/`),
  - `tests/verification/property/` — valid-grammar Lean oracle ↔ C++
    differential specs, cross-domain C ABI model-bound PBT, and TLC
    counterexample projection/replay (currently staged under
    `tests/native/metal/*_lean_differential_prop_spec.cpp` and valid-grammar
    drivers in `tests/ephyra/`),
  - `tests/verification/fuzz/` — malformed/adversarial mutation fuzzers,
    coverage feedback, sanitizer lanes, `MANIFEST.toml`, and minimized
    promoted `seeds/` (currently staged at `tests/ephyra/`),
  - `tests/verification/hunt/` — deterministic cost/temporal search drivers,
    capture workload-shape comparison, and worst-case stress seeds (currently
    staged in `scripts/run_suites/hunt_{ephyra,temporal}.py`).
- Placement rule: use `tests/native/<domain>/*_prop_spec.cpp` for a single
  domain's pure header/predicate; `tests/verification/property/` for valid
  histories against a Lean oracle or cross-domain C ABI;
  `tests/verification/fuzz/` for malformed/adversarial bytes and pre-effect
  rejection; and `tests/verification/hunt/` for valid high-cost schedules.
- Production code generation (`formal/generator/` → `src/*/generated/`) MUST
  remain strictly outside `tests/`; `src/` never depends on `tests/`.

Historical migration mapping (legacy flat `tests/*` and intermediate `tests/native/backend/` dissolved into 1:1 domains above):

| Legacy path | Current location |
|---|---|
| `tests/*_spec.cpp` | `tests/native/<src-domain>/*_spec.cpp` |
| `tests/native/backend/` *(dissolved)* | Split across `tests/native/{pe,bridge,core,shader,resources,pipeline,present,metal,observability}/` |
| `tests/smoke.cpp` | `tests/native/smoke/smoke.cpp` |
| `tests/shader_runner_dxmt9.cpp` | `tests/shader_runner/shader_runner_dxmt9.cpp` |
| `tests/shader_tests/` | `tests/shader_runner/corpus/` |
| `tests/d3d9_conformance/` | `tests/conformance/d3d9/` |
| `tests/wsi_present/` | `tests/integration/wsi_present/` |
| `tests/corpus_sync_smoke.py` | `tests/shader_runner/corpus_sync_smoke.py` |

Meson and helper scripts use the target layout as canonical. Temporary aliases
may be accepted only during a staged migration and must not create a second
source of truth: each test, manifest, and corpus file has one canonical target
owner.

The `shader_runner_dxmt9` binary is built as a Meson test target and runs the
manifest-driven corpus. Meson may execute the whole corpus as one target or split
entries into individual test cases, but both modes must use the same
`MANIFEST.toml` and provenance rules.

---

## 11. Provenance Block

Every `.shader_test` file opens with a provenance block. The block is pure comments
(`;` prefix) so the vkd3d parser ignores it.

**vkd3d-sourced test:**

```
; [provenance]
; source: vkd3d
; source_kind: third-party-fixture
; license: LGPL-2.1-or-later
; license_scope: third-party-fixture
; upstream-url: https://gitlab.winehq.org/wine/vkd3d
; upstream-commit: 5a47802
; oracle: shader_runner_d3d9
; oracle-env: Windows 11 / WARP
; oracle-date: 2026-03-29

[require]
shader model >= ps_2_0

[pixel shader]
...
```

**Wine visual.c behavioural oracle:**

```
; [provenance]
; source: wine/visual.c:fog_test
; source_kind: behavioral-oracle
; license: LGPL-2.1-or-later
; license_scope: external-not-vendored
; upstream-url: https://github.com/wine-mirror/wine
; upstream-commit: d3a9f12
; oracle: real D3D9 hardware (recorded in Wine test history)
; oracle-date: 2026-03-29

[require]
shader model >= ps_1_1
...
```

**Math-derived test:**

```
; [provenance]
; source: dxmt9
; source_kind: project-authored
; license: MIT
; license_scope: project-mit
; oracle: math-derivation
; oracle-date: 2026-03-29
```

The `upstream-commit` field enables drift detection: a script can compare each
file's recorded commit against the current vkd3d or Wine HEAD and flag files that
are behind.

---

## 12. Manifest

`tests/shader_runner/corpus/MANIFEST.toml` is the machine-readable index of the corpus.
Rows for upstream-sourced tests may also carry `upstream-commit` so the sync tool
can keep provenance and manifest state aligned.

### Format

```toml
# MANIFEST.toml — generated and hand-maintained
# Run `scripts/check/check_manifest.sh` to verify it matches the filesystem.

[[test]]
file    = "arithmetic/mad.shader_test"
source  = "vkd3d"
source_kind = "third-party-fixture"
license = "LGPL-2.1-or-later"
license_scope = "third-party-fixture"
models  = ["ps_2_0", "vs_2_0", "ps_3_0", "vs_3_0"]
opcodes = ["MAD"]
status  = "passing"

[[test]]
file    = "flow_control/if_else.shader_test"
source  = "vkd3d"
source_kind = "third-party-fixture"
license = "LGPL-2.1-or-later"
license_scope = "third-party-fixture"
models  = ["ps_2_0", "ps_3_0"]
opcodes = ["IF", "ELSE", "ENDIF"]
status  = "failing"          # implementation pending

[[test]]
file    = "visual_c/fog_test.shader_test"
source  = "wine/visual.c:fog_test"
source_kind = "behavioral-oracle"
license = "LGPL-2.1-or-later"
license_scope = "external-not-vendored"
models  = ["ps_1_1"]
opcodes = ["TEX", "MUL", "ADD"]
status  = "passing"
```

### Enforcement

A Meson custom target `dxmt9-manifest-check` runs `scripts/check/check_manifest.sh`
before the test suite:

```sh
# scripts/check/check_manifest.sh
# Fails if any .shader_test file is missing from MANIFEST.toml
# or if MANIFEST.toml lists a file that does not exist.
find tests/shader_runner/corpus -name "*.shader_test" | sort > /tmp/actual.txt
tomlq -r '.test[].file' tests/shader_runner/corpus/MANIFEST.toml | sort > /tmp/manifest.txt
diff /tmp/actual.txt /tmp/manifest.txt
```

The sync workflow is separate:

```sh
# Refresh vkd3d-sourced tests from a local upstream checkout.
DXMT9_UPSTREAM_ROOT=/path/to/vkd3d bash scripts/tools/sync_corpus.sh

# Report which tracked vkd3d files are behind that checkout.
DXMT9_UPSTREAM_ROOT=/path/to/vkd3d bash scripts/check/check_drift.sh
```

### Queries

```sh
# Opcodes with no passing test (coverage gap):
scripts/run_python.sh scripts/tools/shader_corpus_tool.py gaps --fail-on-metadata-gaps

# Per-file Meson corpus shards use the same status filter:
scripts/run_python.sh scripts/tools/shader_corpus_tool.py list-files --status passing

# Tests behind upstream vkd3d HEAD:
# (compare recorded provenance commits against the configured checkout)
DXMT9_UPSTREAM_ROOT=/path/to/vkd3d scripts/check/check_drift.sh

# Count by shader model:
tomlq -r '.test[] | .models[]' MANIFEST.toml | sort | uniq -c
```
