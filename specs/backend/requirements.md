---
type: "Spec Requirements"
title: "Backend Requirements"
description: "DirectWireEncode and shared Metal translation contracts."
tags: [specs, backend, requirements]
---

# Backend Requirements

DirectWireEncode over a **Shared-Ring Flat Opcode Stream** on Metal 4 is the
sole backend execution architecture (`docs/research/shared-ring-flat-opcode-stream.md`).
Retired requirement numbers are never reassigned. The detailed backend contracts live in four subtopics:
- [DirectWireEncode & Three-Ring Shared Transport](direct-wire-encode/requirements.md) (`R-BACK-45.1`–`R-BACK-45.18`)
- [Pass Lowering (`Conservative` / `TBDR`)](pass-lowering/requirements.md) (`R-BACK-46.1`–`R-BACK-46.9`)
- [Metal 4 Runtime](metal4/requirements.md) (`R-BACK-47.1`–`R-BACK-47.9`)
- [Shared UMA Rings, Dynamic Rename & Lock-Free Lifetime](memory-lifetime/requirements.md) (`R-BACK-48.1`–`R-BACK-48.9`)

Shared contracts below remain applicable.

## 1. Correctness of Translation

**R-BACK-1.1** Every valid V2 draw must produce D3D9-equivalent rendering within
the precision limits of the Metal backend GPU.

**R-BACK-1.2** Recorded writes must be visible before the next Present on the same swapchain.

**R-BACK-1.3** Submission order and exact resource aliases must preserve observable
read/write dependencies; a draw must not read stale attachment contents.

**R-BACK-1.4** Any pass fusion must preserve application-observable effects.

## 2. Command Encoding

**R-BACK-2.1** Only the dedicated Encode thread may consume the shared-ring
flat opcode stream and translate commands to Metal; the application thread writes
flat POD opcodes and issues conditional wakes, never Metal encoding.

**R-BACK-2.2** Producer and Encode must communicate through bounded lock-free
SPSC shared rings (`SharedCommandRing`, GPU-visible UMA `SharedUploadRing`, and
`SharedQueryTable`, `R-BACK-45.15`) with explicit back-pressure, stop/failure
wakeups, decode-time command-ring reclamation, and GPU completion-based UMA
upload and resource reclamation.

**R-BACK-2.3** Warm-path encoding must reuse bounded storage rather than allocate
per draw/state operation from the system heap.

**R-BACK-2.4** Compatible consecutive draws may share a render encoder only when
exact attachment and resource-hazard checks permit it.

**R-BACK-2.5** Eligible full clears must fuse into load actions without changing
D3D9 aspect/rectangle semantics; incompatible boundaries must flush pending clears.

**R-BACK-2.6** Attachment changes and hazards must terminate the active encoder.
Stores default to preservation (`Conservative` baseline); `TBDR` relaxation
requires a separate explicit proof under `R-BACK-46.1`–`R-BACK-46.9`.

**R-BACK-2.7** Hot-path state, draw, clear, and surface traffic must flow through
the persistent shared-ring flat opcode stream.

**R-BACK-2.8** Hot-path submission must elide `wine_unix_call` doorbells while
the Encode consumer is active (`R-BACK-45.17`), achieving fewer than one bridge
call per command batch rather than one crossing per D3D9 operation or chunk.

**R-BACK-2.9** The Encode consumer must copy each shared-ring packet once into
private local storage before validating bounds, alignment, integer overflow,
and handle identities (`R-BACK-45.18`), rejecting malformed input before any
Metal effect.

**R-BACK-2.10** Bounded ring capacities, packet size limits, and
`SharedUploadRing` low-4GB budgets (`R-BACK-45.15`, `R-BACK-48.3`) must bound
all inflight work.

**R-BACK-2.11** The wire ABI must remain POD, fixed-layout, versioned and pointer-free.

**R-BACK-2.12** Present metadata, presentation and completion attach only to the
batch's tail command buffer; prefix completion cannot retire the logical batch.

**R-BACK-2.13** The Encode/Queue layer owns stream consumption, submission,
completion, and dual reclamation (`R-BACK-48.8`): `SharedCommandRing` slots
reclaim via `consumerSeq`/`head` upon copy-once decode, while `SharedUploadRing`
UMA slices, dynamic rename slabs, deferred `OP_RELEASE_OBJECT` handles,
`MTL4CommandAllocator` slots, and deferred `MTLResidencySet` removals survive
until `completedSeqId >= lastUsedSeqId`.

*Retired:* `R-BACK-2.14` (synchronous per-chunk borrowed-span ingress) is
retired and superseded by `R-BACK-45.15`–`R-BACK-45.18`.

**R-BACK-2.15** Encode must validate and execute solely from its single-read
local copy of ring packets and stream-ordered backing identities (`R-BACK-45.5`).

**R-BACK-2.17** PE owns D3D9 semantics, dirty-delta filtering, and flat opcode
writing; bridge owns control/doorbell marshalling; Encode owns copy-once TOCTOU
validation, stream-ordered lifecycle, effective state, and Metal encoding;
Presenter owns drawables.

*Retired:* `R-BACK-2.18` (four-section per-chunk wire envelope) is retired for
the target shared-ring lane and superseded by `R-BACK-45.15`–`R-BACK-45.16`.

**R-BACK-2.19** Headers must use fixed-width integer fields.

**R-BACK-2.20** Every range calculation must reject overflow and out-of-bounds access.

**R-BACK-2.21** Wire schemas must contain no process-local pointers or containers.

**R-BACK-2.22** Resource and object references must use generation-qualified
`{kind, objectId, generation}` identities validated against `WireObjectRegistry`.

**R-BACK-2.24** Unsupported chunk versions must be rejected before effects.

**R-BACK-2.25** Reserved wire fields must be zero and validated.

**R-BACK-2.26** Ordinary state/draw recording must append bounded 8-byte aligned
POD flat opcode packets (`RingPacketHeader` + payload) into the shared ring.

**R-BACK-2.28** Hazard decisions must use exact canonical resource identities,
not probabilistic signals or timing.

**R-BACK-2.29** A single committed `CommandChunk` may produce one or more
`MTL4CommandBuffer` instances chained in submission order on the same
`MTL4CommandQueue`. The chunk's `seqId` covers the entire chain, and
`completedSeqId` advances only after the **final** `MTL4CommandBuffer` in the
chain reaches GPU completion. Sub-`MTL4CommandBuffer` boundaries are
encode-thread implementation detail and must not be visible to the PE side, the
importer, the resource pool, or the present pacing path.

**R-BACK-2.30** When a present-bearing chunk is split into a chain of
`MTL4CommandBuffer` instances under `R-BACK-2.29`, present metadata (drawable
acquisition, `presentDrawable` encoding, frame-token signaling) must attach to
the **last** `MTL4CommandBuffer` of the chain only. Earlier sub-buffers must not
acquire a drawable, must not encode `presentDrawable`, and must not advance the
present-frame-token. Their completion contributes to chunk progress only
through the chain's final fence.

**R-BACK-2.31** Mid-chunk `MTL4CommandBuffer` split decisions must be
deterministic with respect to imported record content, retained handle
metadata, and explicit queue-local state. Split policies based on wallclock
time, GPU progress feedback, or other non-deterministic signals are forbidden.
The encode thread must produce the same chain shape for identical chunk inputs
(R-BACK-2.16 extension).

**R-BACK-2.32** Resource reclaim, transient slab rotation, deferred destruction
gating, and any operation keyed off `completedSeqId` must continue to fire only
when a chunk's `seqId` reaches the completed state per `R-BACK-2.29`. No
backend stage may reclaim or invalidate resources based on the completion of
an intermediate sub-`MTL4CommandBuffer`. Sub-buffer completion order on the GPU
is guaranteed by Metal's same-queue in-order submission and must not be
re-derived by the queue tracker.

**R-BACK-2.33** When a mid-chunk commit policy under `R-BACK-2.29` is active,
the encode thread must enforce a configurable per-chunk chain-length cap.
The default cap is 4 sub-`MTL4CommandBuffer` instances per chunk (chain tail
counted toward the cap). Once the cap is reached the encode thread continues
encoding into the current sub-buffer until `flushRender(Final)` at chunk exit;
no further mid-chunk commit may fire. The cap is necessary because
unbounded splitting at every render-pass boundary on a heavy frame
(`docs/research/g-axis-tuning.md`) accumulates Apple-Silicon tile-flush
overhead that exceeds the pipelining win past ≈4 sub-buffers. A cap value of
0 disables the cap and is reserved for diagnostic A/B comparison; production
runs must use a positive cap.

**R-BACK-2.34** The production default mid-chunk commit policy must be
`per-render-pass` paired with the `R-BACK-2.33` default cap (4). The opt-out
`off` mode must remain reachable through the `DXMT9_MID_CHUNK_COMMIT_POLICY`
env knob so workloads that prefer a 1-CB-per-chunk shape can disable
sub-CB chaining without recompilation. The default trades bounded worst-case
tile-flush overhead (per `docs/research/g-axis-tuning.md`) for reduced
encode-thread latency and drawable-acquire wait on chain-rich frames.

**R-BACK-2.53** *(Retired wire grammar absent.)* Production PE and unix code
must not declare, advertise, negotiate, produce, import, or replay the retired
numeric wire version 1 envelope or records. Numeric wire version 1 and every
unsupported version must be rejected before validation, retention, state
mutation, or queue submission; no retired struct, conversion adapter, or replay
fixture may remain in active code.

**R-BACK-2.54** *(Canonical stable handle-index ABI.)* The canonical command-
chunk format has numeric wire version 2 and must use `uint32_t` handle-table
indices instead of payload-embedded server-wrapper addresses.
Each table entry must carry a schema kind, stable object identifier, and
generation. The generation stamp must be a nonzero full `uint32_t`, and the
device-local registry must match the exact `{kind, objectId, generation}` before
any retain, replay, dispatch, or state-mutation side effect. Releasing a slot at
`UINT32_MAX` generation must retire it instead of wrapping. Null must use the
schema-defined index sentinel and must not occupy a table entry. Every non-null
payload index must fall within its record's canonical handle slice and resolve
to the declared identity. A chunk must contain one wire version only, and
PE/unix negotiation plus the ABI-hash handshake must reject unsupported or
mixed-version builds.

**R-BACK-2.55** *(Canonical sparse draw packets.)* A canonical draw packet must
store fixed draw arguments plus a canonical, typed section-descriptor array (or
inline sparse payload). Only changed state sections and required draw/UP data
may ride the packet or `SharedUploadRing` UMA slice; absent sections mean no
delta, while explicit null identities mean unbind. Section kinds must be unique
and sorted, and every `{offset, byteSize, elementSize, count}` must pass
overflow-safe alignment, non-overlap, and schema-size validation before
applying any state.

**R-BACK-2.56** PE shared-ring writers and Encode local scratch must preserve
bounded reusable capacity after warmup and use exact rollback or fail-stop
boundaries.

---

## 3. Pipeline State Objects

**R-BACK-3.1** The backend must cache compiled `MTLRenderPipelineState` objects.
Two effective DirectWireEncode draw states that produce the same PSO key
must receive the same `MTLRenderPipelineState` object
without recompilation.

**R-BACK-3.2** PSO compilation must not block draw submission on the hot path after
the cache is warm. The first draw call that requires a new PSO may stall; subsequent
draws with the same PSO must not.

**R-BACK-3.3** The PSO key must include exactly the states that Metal bakes into
`MTLRenderPipelineState`: vertex and fragment function identity (including variant
specialization), vertex descriptor layout, render target pixel formats, blend state
per attachment, sample count, and alpha-to-coverage.

**R-BACK-3.4** States that Metal encodes dynamically on the command encoder (cull
mode, fill mode, viewport, scissor, depth bias, stencil reference) must not be part
of the PSO key.

**R-BACK-3.5** The `MTLDepthStencilState` object must be cached separately from the
render PSO. Its key is the set of depth and stencil compare/write state (depth enable,
depth write, depth func, front/back stencil ops and masks).

**R-BACK-3.6** The backend must support async PSO compilation. A PSO may be compiled
on a background thread; the encode thread blocks on first use if compilation is not
yet complete.

**R-BACK-3.7** The PSO cache must be load-warmable from the on-disk Metal 4
`MTL4Archive` (plus rolling `.delta.0`–`.delta.3` companion archives under
`R-BACK-47.6`) using compatible, retained pipeline descriptors. Device
creation must schedule preparation without waiting for all entries; individual
draws may use completed entries or demand compilation under R-BACK-3.9 and
R-BACK-3.18. An archive alone is not an enumerable PSO descriptor database.
Load failures (missing file,
schema mismatch, unsupported GPU family) must fall back to fresh-compile
behavior without blocking device creation.

**R-BACK-3.8** Prewarm scope must be configurable: asynchronous full archive load on device
init (default for shipping builds), lazy on first draw (default for dev), or
disabled (debug). The selected mode must be observable via a counter and the
chosen archive path/identity must be visible in present diagnostics.

**R-BACK-3.9** *(Non-blocking prewarm.)* A successful `Full` prewarm must not
block device creation on archive I/O or deserialization: the load must run
off the device-init critical path (asynchronously), with PSO lookups falling
back to fresh compilation until the load completes, and pipeline-cache
archive writes that race the load must be preserved (queued or merged), not
dropped. Additionally, an archive whose on-disk size exceeds a configurable
guard (`DXMT9_ARCHIVE_MAX_PREWARM_MB`, default generous) must demote to the
lazy path with a diagnostic instead of loading (preventing synchronous
`CreateDevice` aborts on oversized archives).

**R-BACK-3.10** *(Persistence without clean shutdown.)* Archive persistence
must not depend solely on clean device destruction: after the compile set
stabilizes (a bounded new-entry-quiescence or present-count milestone), the
runtime must serialize the archive once mid-session under the existing
`LOCK_EX` + atomic-rename contract, so a process later terminated without
clean teardown still leaves a warm archive. Repeated mid-session saves must
be bounded (no per-present serialization).

**R-BACK-3.11** *(Diagnostic-variant pollution guard.)* Shader variants whose
identity includes a non-default shader debug-env key (the
`DXMT9_DISABLE_*` / `DXMT9_FORCE_*` classifier family) must not be persisted
into the shared production archive: a session with a non-default shader
debug-env key must skip archive save (load may proceed). Rationale: probe
campaigns grew the shared archive `68KB -> 125MB`, which is what armed the
R-BACK-3.9 failure.

**R-BACK-3.12** *(Backend identity canonicalization.)* The backend PSO identity
must be a canonical representation of Metal-visible pipeline state, without
mutating the D3D9 semantic shadow. Portable fixed-function pixel identity must
exclude `alphaTestEnable` and `alphaTestFunc`, because the portable fragment
source evaluates those values from per-draw state. General draw PSO identity
must not vary with sampler min/mag filtering; the independent stretch/blit PSO
may retain its linear-filter bit.

**R-BACK-3.13** *(Inactive blend normalization.)* For an attached color
format, a blend-disabled attachment must canonicalize operations and factors to
`Add`, `One`, and `Zero` while preserving its color-write mask and pixel format.
An invalid or zero color format must canonicalize the complete attachment entry
to the no-attachment identity. An attached blend-enabled entry must preserve
all active blend fields.

**R-BACK-3.14** *(Bounded handle publication.)* Draw PSO handles must be
published through a bounded, append-only table with stable numeric slots and
release/acquire visibility. Publication must not clone the complete slot prefix
per new PSO, and stale generation/invalid handles must fail closed.

**R-BACK-3.15** *(Identity evidence.)* The canonicalization transforms in
R-BACK-3.12/3.13 must be pure, production-called functions covered by native
truth tables. Their model binding is value-level; Metal shader ABI and pixel
behavior remain subject to the separate shader-corpus and GPU-oracle gates.

**R-BACK-3.16** *(Cold PSO diagnostics.)* PSO fanout diagnosis must be an
explicit opt-in observer whose disabled path performs no clock read, key-payload
read, allocation, or lock acquisition after its cached gate. The observer must
separate probe lookup, source generation, source-library lookup, final lookup,
final insertion, and handle publication. Key cardinality must include source
tuple, pre-source backend identity, its vertex-shader, canonical pixel-shader,
clip-mask, vertex-layout, declaration-element, stream-zero offset/stride,
extra-stream offset/stride-shape, FVF, depth-format, and stencil-format
components, and every retained final-key axis; storage must be bounded and
report saturation rather than allocate without limit.
Observer-enabled timing is attribution evidence only and cannot promote a
performance change without a separate observer-off run.

**R-BACK-3.17** *(Vertex-binding identity boundary.)* Runtime vertex-stream
buffer offsets must not participate in shader-source or PSO identity. They
must remain in the per-draw binding/volatile payload consumed by the encoder.
Declaration element layout and stream strides remain identity inputs because
they can affect generated vertex-fetch MSL. The offset normalization must be a
production-called pure transform with native key and generated-source
equivalence coverage; promotion still requires the observer-off GPU oracle.

**R-BACK-3.18** *(Shared compilation jobs.)* Background preparation and demand
compilation of the same canonical function or PSO key must share one in-flight
job per device/cache generation. Publication must be atomic, with one terminal
ready, failed, or cancelled result visible to all waiters. Failure must not
publish an invalid object or silently skip the requiring draw. Retries must be
explicit and bounded; a failed key must not create a compile storm.

**R-BACK-3.19** *(Preparation lifetime and budget.)* Compilation jobs must retain
their immutable inputs and device generation until completion. Shader release,
reset, cache invalidation, and shutdown must not permit stale publication or
use-after-free. Pending work must have bounded concurrency and queued bytes;
budget exhaustion may defer optional prewarm to demand compilation. Shutdown
must stop admission and settle every waiter without holding a cache/queue lock
across Metal compilation or worker join. An uncancellable Metal call may finish,
but its invalidated result must be discarded safely.

**R-BACK-3.20** *(Object-cache identity.)* Render PSO, depth/stencil, and sampler
objects must have separate canonical, equality-checked descriptor keys scoped
to their Metal device and cache generation. Hash equality alone is insufficient.
Shader/compiler profile, specialization, and persistent-cache schema changes
must invalidate incompatible entries. Warm hits must not compile or allocate
new Metal state objects; cache budgets and eviction must preserve objects held
by queued or in-flight work.

**R-BACK-3.21** *(Encoder binding-state reuse.)* Reusing a cached Metal object
does not prove it is bound on the current encoder. Binding-elision state must
be encoder-local and include the effective object/resource generation, slot,
offset, range, and dynamic values consumed by the command. Every new/restarted
encoder begins with unknown bindings. Any alternate encoding path that writes
tracked state must update or invalidate the shadow before the next draw.
Thread-local recent-entry caches must validate device/cache generation and
retain safe ownership across eviction and handle reuse.

**R-BACK-3.22** *(Cache/preparation acceptance.)* R-BACK-3.18–3.21 require native
identity, collision, failure, generation, and restart coverage plus bounded
concurrency/refinement evidence under R-VERIF-1.5–1.8. GPU readbacks must compare
reuse enabled/disabled across encoder breaks and `A -> B -> A` state changes.
Cold and warm measurements must separate compile jobs, joined requests,
first-use wait, cache hits/misses, encoded/elided bindings, memory, and frame
time. Logical D3D9 operations, bridge calls by class, chunk commits, and fallback
counts must show that preparation/reuse adds no per-draw or per-state bridge
calls. Optional observers must have a separate observer-off performance run.

**R-BACK-3.23** *(Forced anisotropic filtering.)* When configured via
`d3d9.samplerAnisotropy` (`-1..16`; `-1` = application default, `0` = force `1`,
`1..16` = override `maxAnisotropy`), `makeSamplerInfo()`
(`src/dxmt9/pipeline/dxmt9_pipeline_cache.mm`) must apply the override as a
pure stateless value transform on eligible samplers. It must preserve pure
`POINT`-filtered samplers (`minFilter == POINT && magFilter == POINT`),
depth-compare (`PCF` / `HWDST`) shadow samplers, and ATI `Fetch4` samplers so
2D UI, font atlases, LUTs, and shadow maps are not corrupted.

**R-BACK-3.24** *(Global mipmap LOD bias.)* When configured via
`d3d9.samplerLodBias` (float, default `0.0`) or `d3d9.clampNegativeLodBias`
(boolean, default `False`), unix draw-state upload
(`src/dxmt9/metal/dxmt9_direct_metal_draw.mm`) must apply the additive bias and
optional negative-bias clamp to per-stage `SAMP_MIPMAP_LOD_BIAS` values. It must
never modify any stage whose raw `SAMP_MIPMAP_LOD_BIAS` DWORD equals the ATI
Fetch4 sentinel (`kFourCcGet4` / `kFourCcGet1`), and must preserve the
zero-bias fast path when `d3d9.samplerLodBias == 0.0` and
`d3d9.clampNegativeLodBias == False`.

**R-BACK-3.25** *(Startup shader archive cache clearing.)* When
`DXMT9_CLEAR_SHADER_CACHE=1` or `dxmt9.clearShaderCache = True` (default
`False`) is set, `src/dxmt9/pipeline/dxmt9_archive_prewarm.mm` must perform
selective cache cleanup once during cold archive initialization strictly before
archive prewarm opens or loads any archive:
- Coordinate via the archive file lock (non-blocking `flock`); if another
  process holds the lock, log one `Warn`, skip deletion, and fall back to
  compile-only for that session.
- Unlink only dxmt9-owned shader archive files for the resolved cache root and
  target (`dxmt9-shaders-v*.metallib-archive`, legacy `.delta`, rolling
  `.delta.0`–`.delta.3`, and stale `.tmp`/`.lock` sidecars), log one `Info`
  summary, and allow the session to build a clean archive.
- Never delete archive files mid-session while `MTL4Compiler` or
  `SerializerGate` holds open references (`R-BACK-47.6`).

---

## 4. Shader Translation

**R-BACK-4.1** The backend must accept D3D9 shader bytecode for SM 1.x, 2.0, and 3.0
vertex and pixel shaders and produce Metal shader functions that compute equivalent
results.

**R-BACK-4.2** The backend must accept `FFPKeyVS` and `FFPKeyPS` values from the core
and produce Metal vertex and fragment functions that implement D3D9's fixed-function
lighting, transform, texture combining, and fog behavior for those keys.

**R-BACK-4.3** Compiled shader functions (both from bytecode and from FFP keys) must
be cached persistently across process restarts, keyed by a stable hash of the input
(bytecode content hash or FFP key value plus variant parameters). Recompilation on
cache hit is not permitted.

**R-BACK-4.4** The half-pixel offset correction (as specified in core/spec §7) must
be applied to every vertex shader before translation. The translation output must
include this correction.

**R-BACK-4.5** Alpha test (as specified in core/spec §8) must be encoded in pixel
shader variants when required by the key. The pixel shader must execute
`discard_fragment()` for failing fragments before any color output.

**R-BACK-4.6** Programmable pixel-shader translation must not use a default
texture-coordinate V flip to compensate for D3D/Metal coordinate differences.
The generated MSL sampling path must preserve the D3D V coordinate unless the
diagnostic `DXMT9_DEBUG_FORCE_PIXEL_V_FLIP` flag is enabled. This debug flag is
not part of normal rendering correctness and must stay independent from
`DXMT9_DEBUG_FLIP_VERTEX_Y`.

**R-BACK-4.7** Clip planes enabled via `D3DRS_CLIPPLANEENABLE` must be emitted as
`[[clip_distance]]` outputs in the vertex shader. This is a Metal hardware feature
that must not be emulated with fragment shader discards.

**R-BACK-4.8** The shader compile path must persist compiled pipeline data sets
to a process-shared on-disk Metal 4 `MTL4Archive` (base + rolling `.delta.0`–`.delta.3`,
serialized under `SerializerGate` per `R-BACK-47.6`), keyed by SHA-1 of the
input bytecode plus variant key.
Subsequent process starts must load from this archive before any compile
attempt; archive misses fall through to compile and write back. The archive
identity (file path, version) must be cross-process consistent so multiple
dxmt9 instances can warm each other's caches.

**R-BACK-4.9** Shader-source generation must be independent of the Wine guest's
locale and inherited floating-point control environment. D3DBC float payloads
must be classified from their IEEE-754 bits before conversion, including
signaling NaN, infinity, and signed zero. Finite MSL literals must use one
locale-independent round-trip conversion whose result is invariant when
first-use generation moves between producer, replay, and encode threads. The
formatter must not route through locale-backed iostream or `printf` floating
conversion. Native evidence must pin representative finite and special-value
bit patterns, and any scheduling lane that changes first-use placement must
retain a wild shader-compilation progress check.

**R-BACK-4.10** Runtime source compilation must use an explicit, versioned
Metal language and floating-point profile shared by Wine-hosted rendering,
native replay, and compiler-derived diagnostic pipelines. The profile must not
depend on the host executable's linked SDK or Metal's implicit options. The
current profile is MSL 2.4 with fast math/functions and explicit invariant
vertex-position outputs (`[[position, invariant]]`). The compile-option
`preserveInvariance` remains false; it is not the position attribute.
This preserves the established Wine rendering contract. Unsupported compilation
must fail normally, not fall back to a host-selected language. Creation lineage
must record the actual options passed to Metal and propagate them through
library/function/PSO identity. Source-text equality with unknown options is not
evidence of equivalent compilation. Native real-Metal tests must pin the
compiler-reported language and concrete vertex-position arithmetic;
strict retained-input GPU comparisons remain the
integration gate.

**R-BACK-4.11** *(Shader-known preparation.)* The unix shader/cache owner must
permit asynchronous preparation of immutable shader translation, libraries,
and functions once their complete input keys are known. Draw-dependent vertex
layouts, attachment formats, specialization, and PSO variants remain deferred
until their keys are known; preparation must not enumerate their Cartesian
product. PE retains D3D9 validation/error semantics and sends only the existing
bounded shader payload/handles. Metal compilation remains unix-side and obeys
R-BACK-3.18/3.19 and the explicit profile in R-BACK-4.10.

**R-BACK-4.12** *(Lenient clear tolerance & strict-float cache isolation.)*
When `d3d9.lenientClear = True` (`DXMT9_LENIENT_CLEAR`, default `False`),
`viewportCoversAttachment` permits up to 8 pixels of viewport alignment slack
(`vpX <= 8 && vpY <= 8 && vpX + vpW + 8 >= surfW && vpY + vpH + 8 >= surfH`)
for fast load-action clears. When `d3d9.floatEmulation = Strict`, stage IR/AIR
cache keys and `MTLCompileOptions.mathMode` (`MTLMathModeSafe`) must isolate
strict-float shader libraries from default fast-math libraries.

---

## 5. Resource Allocation

**R-BACK-5.1** `createBuffer()` must return a handle to a GPU-accessible
`MTLBuffer` allocated with `MTLResourceHazardTrackingModeUntracked`
(`R-BACK-47.5`). The storage mode must follow the Apple Silicon UMA matrix in
`R-BACK-48.1`: `D3DPOOL_DEFAULT` with no CPU writes maps to
`MTLStorageModePrivate`; `D3DPOOL_DEFAULT | D3DUSAGE_DYNAMIC` and
`D3DPOOL_MANAGED` map to `MTLStorageModeShared`.

**R-BACK-5.2** `createTexture()` must return a handle to a `MTLTexture` with the
correct pixel format, dimensions, mip count, array count, and texture type (2D, cube,
3D, or array).

**R-BACK-5.3** `mapBuffer(handle, D3DLOCK_DISCARD)` must return a writable pointer to
a fresh, non-overlapping buffer region. The previous contents are undefined. The
implementation may return a new sub-allocation within a ring buffer.

**R-BACK-5.4** `mapBuffer(handle, D3DLOCK_NOOVERWRITE)` must return a pointer to the
current buffer allocation. The backend may assume the caller will not overwrite
in-flight regions. No synchronization against the GPU is required.

**R-BACK-5.5** `mapBuffer` with neither `DISCARD` nor `NOOVERWRITE` must wait until
the GPU has completed all commands that read from the buffer before returning,
except for `D3DPOOL_MANAGED` buffers covered by the CPU-shadow/versioned-backing
contract in R-BACK-5.11.

**R-BACK-5.6** `destroyBuffer()` and `destroyTexture()` must not free the underlying
Metal object until all in-flight GPU commands that reference it have completed.

**R-BACK-5.7** D3D9 pool / usage combinations must map to Apple Silicon Metal 4
UMA storage modes (`MTLResourceHazardTrackingModeUntracked`) according to
`R-BACK-48.1`. The mapping must be selected at resource create time, must not
change for the resource's lifetime (except explicit `Memoryless -> Private`
promotion under `R-BACK-46.6`), and must be identical between buffers and
textures of the same pool/usage class. Discrete Intel/AMD `MTLStorageModeManaged`
staging branches are retired.

**R-BACK-5.8** `D3DUSAGE_DYNAMIC` buffer rename (on `D3DLOCK_DISCARD`) must
draw non-overlapping `(mtlBuffer, offset, size)` slices from a GPU-visible UMA
slab ring (`R-BACK-48.4`). If all slabs in the ring are in flight, the backend
must allocate a bounded overflow slab rather than blocking on prior GPU
completion.

**R-BACK-5.9** Many small textures (sub-`64 KB` allocation footprint, e.g.
D3D9 lightmaps, decals, glyph atlases, particle sprites) must be backed by a
shared `MTLHeap` (`MTLResourceHazardTrackingModeUntracked`) of appropriate
storage mode rather than individual `newTextureWithDescriptor:`. Heap residency
is tracked at the queue-wide `MTLResidencySet` level (`R-BACK-47.4`), eliding
per-texture residency tracking. Textures larger than the heap-eligibility
threshold or with usage flags incompatible with heap allocation fall through to
direct allocation.

**R-BACK-5.10** `MTLHeap` capacity must grow geometrically with a configurable
ceiling. Heap exhaustion must trigger allocation of a new heap rather than
falling back to direct allocation, so subsequent residency cost stays bounded.
Heap reclamation is deferred until all heap-backed textures are freed (same
sequence-ID waterline gate as direct allocations, `R-BACK-48.8`).

**R-BACK-5.11** A writable `D3DPOOL_MANAGED` buffer lock must never block on an
in-flight GPU backing (`R-BACK-48.6`). On Apple Silicon UMA, an idle
`MTLStorageModeShared` backing updates in place; if the active backing is still
in flight, the write rotates to another idle or freshly allocated versioned
backing. Every draw referencing a versioned `MANAGED` buffer captures its
concrete backing generation, each backing carries its own last-used sequence
watermark, and retirement waits for `completedSeqId >= lastUsedSeqId`
(`BufferBackingVersioning.tla`). Read-only locks must not rotate or upload.

**R-BACK-5.12** A `D3DPOOL_DEFAULT | D3DUSAGE_DYNAMIC` lock carrying
`D3DLOCK_NOOVERWRITE` must write directly into and publish only its validated
`(offset, size)` sub-range in the active UMA slice (`R-BACK-48.5`) without
copying or mutating unrelated bytes that may still be read by in-flight draws.
Range arithmetic must be overflow-safe and reject out-of-bounds publications
before modifying memory (`NoOverwriteByteRange.tla`).

**R-BACK-5.13** *(Texture usage policy.)* Texture descriptors must derive
`ShaderRead`, `RenderTarget`, `ShaderWrite`, and `PixelFormatView` usage from
supported operations and required view formats, not blanket flags. Omitting a
flag must never make a supported D3D9 operation unavailable. Where a later use
requires broader usage, the backend must either choose a sufficient descriptor
initially or perform the content-preserving transition in R-BACK-5.15. This
policy preserves opportunities for driver-managed lossless GPU compression;
it does not alter D3D9 DXT/BC format semantics or guarantee hardware compression.

**R-BACK-5.14** *(Feedback classification.)* Before encoding a draw, the unix
backend must compare sampled textures against color, depth, and stencil
attachments by backing allocation/generation and overlapping mip, slice, and
aspect ranges, including views and aliases. Unknown dynamic sampling ranges
must be conservatively widened. Identity comparison of wrapper handles alone
is insufficient. Sequential render-then-sample and disjoint-subresource uses
must remain distinguishable from overlapping read/write feedback. Accepted
D3D9 behavior must have an explicit Metal-legal ordering/copy strategy;
`PixelFormatView` alone is not synchronization or proof that feedback is legal.
This contract does not promise defined pixels for undefined D3D9 feedback.

**R-BACK-5.15** *(Storage transition transaction.)* A required texture usage/view
transition must preserve every defined live subresource, including supported
depth/stencil, MSAA/resolve, and format-reinterpretation semantics. The backend
must order prior writes, prepare the replacement and required copies, then
publish one new backing generation and invalidate dependent views/bindings.
Queued draws retain their captured generation; old storage retires only after
its last-use completion watermark. Allocation/copy failure must not publish a
partial replacement or silently drop the draw. Replacement preserves the
pool/storage-mode contract of R-BACK-5.7.

**R-BACK-5.16** *(Texture policy acceptance.)* R-BACK-5.13–5.15 require native
descriptor and alias/range truth tables, bounded transition/lifetime refinement
with production model binding, and GPU content oracles under R-VERIF-1.5–1.8.
The matrix must cover sRGB/linear views, mip/slice overlap, depth/stencil,
MSAA/resolve, render-to-texture ordering, replacement failure, and in-flight
retirement. Unsupported combinations must have explicit negative expectations.
Performance evidence must report usage/view choices, transitions, copy bytes,
pass breaks, memory, and frame time on exact hardware/macOS builds; compression
or bandwidth claims require GPU evidence, not inference from usage flags.

**R-BACK-5.17** *(Opt-in same-size depth backing aliasing — `d3d9.aliasSameSizeDepth`.)*
When `d3d9.aliasSameSizeDepth = True` (`DXMT9_ALIAS_SAME_SIZE_DEPTH`, default `False`),
non-MSAA (`sampleCount == 1`), single-mip (`mipLevels == 1`), non-shared 2D
depth-stencil surfaces and textures sharing the same `(width, height, bucket)`
must alias one canonical `StorageModePrivate` `MTLTexture` with
`RenderTarget | ShaderRead` usage (never `StorageModeMemoryless`,
`discardable = false`, `undefinedAspectMask = 0`). 16-bit depth (`Depth16Unorm`)
and 24/32-bit depth (`Depth32Float_Stencil8`, falling back to
`Depth24Unorm_Stencil8`) live in strictly disjoint buckets. Backings are tracked
via a `weak_ptr` registry with a unique `aliasGroupId` returned by
`resolveOwningTextureId` so TBDR/hazard tracking unifies reads and writes across
aliased handles, while retirement obeys sequence-ID waterlines.

---

## 6. Presentation

**R-BACK-6.1** A present command must display the most recently rendered frame on
the associated window. When `D3DPRESENT_INTERVAL_ONE` (vsync) is requested, drawable
availability and vsync pacing are handled by the presenter/encode path. The
application-facing wait is governed by frame-latency tokens, not by synchronous
drawable acquisition in the device object.

**R-BACK-6.2** A present command with `D3DPRESENT_INTERVAL_IMMEDIATE` MUST NOT
block the producer or Metal 4 command queue on vsync.
`CAMetalLayer.displaySyncEnabled` MUST be `NO` on synchronous Immediate paths
(`dxmt9.asyncPresent = False` or async-ineligible presents) and unsynced async
paths (`dxmt9.asyncPresentDisplaySync = False`). When Fast Sync / Mailbox is
active (`dxmt9.asyncPresent = True` and `dxmt9.asyncPresentDisplaySync = True`,
`R-BACK-6.17`), `CAMetalLayer.displaySyncEnabled` MUST be `YES` strictly on the
decoupled async presenter's layer (`resolvePresentLayerDisplaySync`) while
keeping producer submission unlocked.

**R-BACK-6.3** After `present()` returns, the back buffer contents are undefined
(consistent with `D3DSWAPEFFECT_DISCARD`). The next render pass targeting the back
buffer must use `MTLLoadActionDontCare` or `MTLLoadActionClear`, not `MTLLoadActionLoad`.

**R-BACK-6.4** A present-bearing command chunk must be assigned a monotonically
increasing frame token when it is accepted by the backend queue.

**R-BACK-6.5** Frame-latency waits must target queue/presenter completion of frame
tokens. A frame token is complete only after the Metal command buffer carrying that
present has completed.

**R-BACK-6.6** Frame-latency waits must not be satisfied merely because the encode
thread dequeued, began encoding, or committed the chunk. Encode progress and present
completion are separate timelines.

**R-BACK-6.7** `setMaxFrameLatency(n)` must configure how many present-bearing frame
tokens may remain incomplete. The default is 4. The effective value must be clamped
to the range accepted by the core requirements.

**R-BACK-6.8** The presenter owns drawable acquisition, layer synchronization, and
`presentDrawable` encoding. The command queue owns frame-token allocation and
completion signaling. The API/device layer must not own presenter timing state.

**R-BACK-6.9** Present diagnostics must expose the selected source validity, source
handle/texture identity, source size, format, sample count, render-pass source size,
and destination size. These counters must make a valid 1280x720 SFIV source
distinguishable from missing source, missing texture, resolve, or invalid-size
present failures before present-policy tuning is considered.

**R-BACK-6.10** When an Immediate present still uses the engine-default maximum
frame latency, the backend scheduler must apply an effective one-frame
present-completion boundary. This stricter scheduling bound must not change the
public maximum-frame-latency value. Synchronized presents must retain the normal
default, and a non-default application or environment override must remain
authoritative. The inline queue-sequence boundary and commit-replay
present-ordinal boundary must resolve the same effective latency for the same
present.

**R-BACK-6.11** Presenter drawable acquisition must resolve once into one typed
policy: `Sync`, `PreAcquire`, `SyncOnSubmit`, or `Async`. `Sync` is the default.
Every alternative must preserve Presenter ownership, the frame-token timeline,
and identical Present source selection. Multiple legacy boolean selectors must
resolve deterministically with `Async > SyncOnSubmit > PreAcquire > Sync` until
a canonical single selector replaces them.

**R-BACK-6.12** Present-boundary timing must resolve once into one typed policy.
`PresentCompletion` is the production default; `Default`, `AfterAcquire`, and
`Completion` are stable alternatives. `DeferredPresentCompletion` remains an
experimental candidate, and `Disabled` remains a diagnostic override. Multiple
legacy selectors must use the documented deterministic precedence. No boundary
policy may move drawable ownership out of Presenter, signal completion before
the owning Metal command buffer completes, or weaken explicit resource/query
drains.

**R-BACK-6.13** *(Frame-rate limiter.)* `Presenter` must support a frame-rate
limit configured via `d3d9.maxFrameRate` or `dxmt9.preferredMaxFrameRate`
(integer FPS; `0` = disabled; `d3d9.maxFrameRate` takes precedence if both are
set). When `N > 0`, the presenter must enforce a minimum inter-present interval
of `1.0 / N` seconds using `dxmt9.frameLimiterMode = auto | metal | cpu` (default
`auto`):
- `metal` (and `auto` when `N` cleanly divides the active display refresh rate):
  use CoreAnimation/Metal pacing (`presentDrawable:afterMinimumDuration:`).
- `cpu` (and `auto` when `N` does not cleanly divide the display refresh rate):
  use monotonic high-precision CPU-side deadline pacing so arbitrary targets
  (such as `30`, `59`, `60`, or `72` on a 60 Hz or 120 Hz/ProMotion display)
  remain accurate for physics-locked D3D9 titles.
Frame limiting must preserve `PresentIdAba` and
`PresentFrameLatency` safety invariants and must never stall `Device::Reset` or
device teardown.

**R-BACK-6.14** *(Unified presentation interval and latency overrides.)*
`d3d9.presentInterval` (integer; `-1` = application default, `0` = force VSync
OFF, `1..4` = force synchronized interval `N`) must override presentation
interval policy uniformly (`DXMT9_DISABLE_VSYNC=1` remains a backward-compatible
alias equivalent to `d3d9.presentInterval = 0`). `d3d9.maxFrameLatency` (integer
`0..16`; `0` = default) must bind to the same presenter latency boundary as
`DXMT9_MAX_FRAME_LATENCY`, preserving `R-BACK-6.7` and `R-BACK-6.10` semantics.

**R-BACK-6.15** *(MetalFX Spatial swapchain upscaling.)* `dxmt9.metalFxSpatial`
(boolean, default `False`; env alias `DXMT9_METALFX_SPATIAL=1`) and
`dxmt9.metalFxSpatialFactor` (float, clamped `1.0..4.0`, default `2.0`) must
enable MetalFX Spatial upscaling on output presentation when supported by
Metal 4 hardware:
- Upscaling operates strictly on the presented backbuffer inside
  `src/dxmt9/present/`, updating `CAMetalLayer.drawableSize` (clamped to
  display backing-scale limits) and selecting perceptual vs linear color
  processing according to backbuffer sRGB state.
- Game-visible backbuffer dimensions, `GetBackBuffer`, `GetFrontBufferData`,
  and viewport coordinates must remain unchanged.
- Any intermediate textures/scalers must obey `ResidencySetTracker` and
  sequence-ID `ResourceLifetime` rules.
- If MetalFX Spatial is unsupported on the device/format or scaler creation
  fails, `dxmt9` must log one `Warn` and fall back cleanly to unscaled
  presentation.

**R-BACK-6.16** *(Metal HUD integration and runtime identity.)* Enabling
macOS's built-in Metal Performance HUD (`MTL_HUD_ENABLED=1`) must continue to
attach and render on dxmt9's `CAMetalLayer`. When `MTL_HUD_ENABLED` is enabled
and `dxmt9.hud = True` (default `True`), `Presenter` must publish concise custom
HUD metrics via `_CADeveloperHUDProperties`, preferring the macOS 26+
`FPMTLMetricsServiceInternal` selectors
(`addMetric:name:unit:nameColor:valueColor:visualType:options:`,
`updateLabelMetric:label:`, `removeMetric:`) and falling back to legacy label
selectors (`addLabel:after:`, `updateLabel:value:`, `remove:`) when only the
legacy surface is present:
- `dxmt9.hudDetail = minimal` (default): `dxmt9 Metal4/AIR` (or `Metal4/MSL`)
  with concise version value, live `Present` mode (e.g. `Async+DSync 60Hz`,
  `Async Unsynced`, `VSync`, `Clock 90Hz`, `Cap 60`, `Sync`), compact active
  `Options` summary (prioritizing `VAL`, `TBDR`/`Cons`, `HDR`, `FX<N>x`,
  `AF<N>`, `LOD`, `SM`, `FP`, `Cache`, `@profile`, and non-default workaround
  flags within a 24-character budget), and live `Actual FPS` (rendered D3D9
  presents/sec measured inside `HudOverlay` without requiring
  `DXMT9_PERF_COUNTERS=1`).
- `dxmt9.hudDetail = full`: adds lightweight runtime rows sourced from already
  built-in `CounterSnapshot` and `MTL4CommitFeedback` counters (`Draws / Passes
  / CB` and `GPU / Present Wait`, or combined single line on legacy fallback)
  without requiring a Perfetto SDK build (`-Ddxmt9_perfetto=true`).
`_CADeveloperHUDProperties` and its selectors must be resolved dynamically via
`objc_lookUpClass` and `respondsToSelector:` so absent private SPI on any macOS
release silently no-ops without Objective-C exceptions or device-init failure.
HUD updates must be rate-limited (at most once per 250–500 ms on the
present/finish boundary, anchored on the first presented frame), skipped
completely when disabled, and removed cleanly on presenter or device teardown.

**R-BACK-6.17** *(Decoupled latest-frame asynchronous presentation.)*
`dxmt9.asyncPresent` (boolean, default `True`; env alias
`DXMT9_ASYNC_PRESENT=0|1|false|true|no|yes`, set `0`/`False` to opt out) must
enable a HedgehogWSI-inspired decoupled latest-completed-frame presenter
strictly for eligible uncapped `ImmediateUnlocked` presents:
- Display-sync default: `dxmt9.asyncPresentDisplaySync` (boolean, default
  `True`; env alias `DXMT9_ASYNC_PRESENT_DISPLAY_SYNC=0|1`, set `0`/`False` to
  opt out) must pace only the decoupled async presenter's `CAMetalLayer` to
  display refresh (`displaySyncEnabled = YES`) via Lean-proved
  `resolvePresentLayerDisplaySync`, keeping the producer and Metal 4 queue
  unlocked while removing 60 Hz beat jitter and GPU queue contention.
- Refresh-rate-agnostic `presentedTime` deadline scheduling: when async
  display-sync is active, `runAsyncPresentLoop()` drives a single
  `displayPeriodNs`-based `AsyncPresentDeadlineController` (automatically
  supporting 60 Hz, 120 Hz ProMotion, 144/240+ Hz, and monitor switches via
  `DisplayCaps.refreshHz` + `CAMetalDrawable.presentedTime` phase/period
  refinement with outlier rejection). The presenter thread executes an
  interruptible `waitUntilDeadlineOrStop` (waking in 0 ms on stop or generation
  bump) strictly **before** `[CAMetalLayer nextDrawable]` so drawable queue
  depth stays at 1 while below-refresh rendering incurs zero added sleep
  (`sleepNs == 0`). Adaptive `leadNs` tracks blit completion EMA plus
  missed-deadline feedback clamped within Lean-proved bounds.
- Eligibility gate: `dxmt9.asyncPresent == True`, `SyncInterval == 0` (or
  `DXMT9_DISABLE_VSYNC=1`), `maxFrameRate == 0`, `presentClockHz < 24`,
  non-headless, no active Metal GPU capture (`DXMT9_METAL_CAPTURE_DESTINATION`),
  and no pending present-mirror reservation. Paced, VSync, frame-limited,
  clock-paced, capture, and mirror presents must remain on the synchronous
  presenter path (`R-BACK-6.11`–`6.14`).
- Bounded ring & ownership: `Presenter` owns a bounded 5-slot private Metal
  texture ring (`Free -> Acquired -> Submitted -> ReadyLatest -> Presenting ->
  Free`) synchronized by a short mutex + condition variable (explicitly **not**
  wait-free). All-busy slots must skip producer encoding cleanly rather than
  moving a `CAMetalLayer.nextDrawable()` stall onto the producer thread.
- GPU completion & supersession: A slot becomes `ReadyLatest` only after its
  owning Metal 4 command buffer finishes successfully via
  `MTL4CommitFeedback` (`ok == true`). Monotonic serial ordering prevents an
  older completion from overwriting a newer `ReadyLatest` slot; superseded
  ready slots immediately return to `Free`. Failed command buffers retire the
  slot straight to `Free`.
- Single drawable owner & post-`nextDrawable` late-latch: Exactly one
  presenter thread (`QOS_CLASS_USER_INTERACTIVE`) calls
  `[CAMetalLayer nextDrawable]` (with `allowsNextDrawableTimeout = YES` inside
  `@autoreleasepool`) **before** calling `claimFreshestReady()`, then blits the
  latched texture to the drawable on an independent `MTLCommandQueue`. Slots
  never return to `Free` until the presentation blit command buffer completes.
- Generation-tagged barriers & teardown: Layer-property/size changes, mode
  transitions, and teardown increment `generation`, retire stale ready slots,
  and wait for any in-flight `Presenting` slot to finish before mutating or
  releasing layer/ring resources. Callback ownership uses
  `std::shared_ptr<AsyncLatestFrameRingState>` so in-flight GPU completion
  callbacks remain safe if `Presenter` tears down concurrently.

**R-BACK-6.18** *(Opt-in closed-loop low-latency frame pacer.)*
`dxmt9.lowLatencyPacer` (`off | vsync_jit | ema`, default `off`; env alias
`DXMT9_LOW_LATENCY_PACER`) must provide an opt-in pre-acquire pacing controller:
- `vsync_jit`: Active only on synchronized/FIFO presents (`DisplaySynced` or
  `PacedDuration`, never `ImmediateUnlocked`). Uses a bounded closed-loop
  servo driven by observed residual blocking wait
  (`max(acquireWaitNs, submitBlockNs)`), targeting `2.0 ms`, stepping up at
  `> 2.25 ms` (bounded by `maxStepUp = 1.50 ms`), backing off aggressively
  below `1.20 ms`, and hard-capped at `15.0 ms`. Resets to `0` on resize,
  mode change, dropped/occluded drawable (`nextDrawable == nil`), or teardown.
- `ema`: Paces CPU frame submission using `EMA(gpuExecNs - cpuBuildNs)` clamped
  to `[0, 15.0 ms]`.
- `off` (default): Zero added sleep and zero behavioral change.

**R-BACK-6.19**–**6.21** *(Opt-in GPU Optical Flow + `MTL4FXFrameInterpolator` over HedgehogWSI.)*
Two-slot `PrevAnchor` pinning (`R-BACK-6.19`), half-refresh JIT pacing and
dual-tick cadence (`R-BACK-6.20`), and the planned Presenter-side Optical Flow +
`MTL4FXFrameInterpolator` pass (`R-BACK-6.21`) are specified in
[`frame-interpolation/requirements.md`](frame-interpolation/requirements.md).

---

## 7. Thread Safety

**R-BACK-7.1** Shared-ring submission between PE and Unix is strictly lock-free
SPSC (`R-BACK-45.16`). When an application enables `D3DCREATE_MULTITHREADED`,
PE must serialize concurrent caller threads at the COM entry boundary before
writing to any shared ring.

**R-BACK-7.2** Internal backend threads (Encode thread, completion feedback,
async compiler workers) must not be visible to or callable by PE, and hot-path
resource lookup must use lock-free dense generation-tagged slot tables rather
than per-draw mutexes (`R-BACK-48.7`).

**R-BACK-7.3** Resource destruction (`destroyBuffer`, `destroyTexture`, and
deferred `OP_RELEASE_OBJECT`) must be safe to invoke while in-flight GPU work
references the resource, retiring allocations, `MTLResidencySet` entries, UMA
slices, and dense slots strictly after GPU `completedSeqId >= lastUsedSeqId`
(`R-BACK-47.4`, `R-BACK-48.8`).

---

## 8. Wine Bridge

**R-BACK-8.1** On Wine, the backend must use the `winemetal` unix-lib thunk mechanism
to cross the Win32/macOS boundary. Direct Objective-C or Metal API calls must not
appear in the PE-side code.

**R-BACK-8.2** The shader compilation path (D3DBC → SPIR-V → MSL, or direct
translation) must be callable from the Win32 side via the `airconv`-style thunk
interface.

**R-BACK-8.3** All Metal object handles passed across the boundary must be opaque
integer handles, not Objective-C object pointers.

**R-BACK-8.4** The thunk mechanism must be used for conditional ring doorbell
wakes, coarse resource/lifecycle synchronization, oversized fallback transfers,
and WSI control—never per D3D9 draw or state operation and never unconditionally
per command batch when the Encode consumer is active (`R-BACK-45.17`).

**R-BACK-8.5** The Wine bridge must expose diagnostic counters for bridge calls and
time spent in each bridge class. At minimum this includes ring doorbell wakes,
elided wakes, ring-full waits, `SharedUploadRing` allocations / direct-ring hits
and oversized fallbacks, resource create/destroy/map/unmap calls, frame-token
waits, shader compiler calls, and any compatibility fallback.

---

## 9. Surface Operations

Detailed API contracts, validation rules, and bridge-recording policy are defined in
[`surface-ops/requirements.md`](surface-ops/requirements.md). The backend design for
Metal replay is defined in [`surface-ops/spec.md`](surface-ops/spec.md).

**R-BACK-9.1** `submitSurfaceCopy()` (used by `UpdateSurface` and `UpdateTexture`)
must correctly copy all specified mip levels and cube/array slices. Row pitch and
slice pitch from the source must be respected exactly. The operation must cross the
Wine PE/unix boundary as POD chunk records, not as per-copy bridge calls.

**R-BACK-9.2** `submitStretchRect()` must produce correct results for both same-size
(blit) and scaled (render pass) copies. The `MTLSamplerMinMagFilter` used for scaled
copies must match the requested `D3DTEXTUREFILTERTYPE`.

**R-BACK-9.3** `submitReadback()` (used by `GetRenderTargetData`) must block the
calling thread until the GPU has written the result to the staging buffer and all
prior writes to the source render target are visible. It must not return until the
data is CPU-readable and copied to the D3D9 destination allocation.

**R-BACK-9.4** `submitColorFill()` must produce a correctly filled surface region.
For full-surface fills, `MTLLoadActionClear` must be used. For partial fills, a
scissored render pass or fragment shader fill must be used.

**R-BACK-9.5** All surface operations must be recorded as command records in the
current chunk, except readback which must additionally commit the current chunk and
wait for completion before returning.

**R-BACK-9.6** Surface operation command records must be fixed-layout POD records
with handle-table references and payload offsets. They must not contain closures,
lambdas, process-local pointers, COM object pointers, or Objective-C object pointers.

---

## 10. Clip Planes

**R-BACK-10.1** When the production draw state has `clipPlaneMask != 0`, the
vertex shader must evaluate every enabled D3D9 clip plane (maximum 6 source
planes) per half-space: a single active plane emits scalar
`float clipDistance0 [[clip_distance]]`, while two or more active planes emit
`float clipDistance [[clip_distance]] [6]` on the vertex output struct (without
exposing `clip_distance` in the fragment `[[stage_in]]` struct, and using the
MSL emitter fallback where Direct AIR emits scalar `clip_distance` only).

**R-BACK-10.2** With a fixed-function vertex pipeline, the core must transform
world-space clip planes into clip space using the inverse of `View * Projection`;
the world transform must not be included. With a programmable vertex shader,
the core must preserve the app-provided clip-space coefficients unchanged. The
resulting planes must be passed through the fixed-function uniform buffer or a
dedicated small constant buffer.

**R-BACK-10.3** `clipPlaneMask` must be part of the vertex shader variant key. Draws
with different `clipPlaneMask` values must not share a compiled vertex shader.

---

## 11. Multisampling

**R-BACK-11.1** When a render target has `sampleCount > 1`, the `MTLRenderPassDescriptor`
must use a multisample texture as the color attachment with
`storeAction = MTLStoreActionMultisampleResolve` and a single-sample resolve texture.

**R-BACK-11.2** The `PSO.rasterSampleCount` must match the render target's sample
count. A draw call to a 4× MSAA render target must use a PSO compiled with
`rasterSampleCount = 4`.

**R-BACK-11.3** `GetRenderTargetData` on a multisample render target must resolve to
the single-sample texture first, then read back from the resolve texture.

---

## 13. Tile-Shader FFP (Apple Silicon Candidate)

These requirements define an Apple-Silicon-specific candidate path for D3D9
fixed-function fragment effects. Portable is the stable FFP provider. Tile-auto
must resolve to portable until the implementation proves fragment-coverage and
prior-attachment preservation in addition to workload benefit; selection occurs
per render pass from queue-cached GPU capability and render-pass shape.

**R-BACK-13.1** On GPU families that support programmable blending and tile
shaders (`MTLGPUFamilyApple3` and later), the backend may emit FFP fog,
alpha-test, and alpha-to-coverage as tile-stage code instead of executing
them as fragment-stage `discard_fragment()` / fragment-stage scalar ops. The
choice between portable and tile-shader paths must be made per render-pass
descriptor, not per draw, so a pass cannot mix the two.

**R-BACK-13.2** Tile-shader FFP must produce results bit-identical to the
portable fragment path within the precision limits already permitted by
`R-BACK-1.1`. Where Metal's tile stage cannot reproduce a D3D9 corner case
(extreme alpha-test reference values, specific fog non-linear modes), the
selector must fall back to the portable path for that pass, not produce a
different result.

**R-BACK-13.3** The PSO key must include a tile-FFP-mode bit. Two draws with
the same FFP key but different tile-mode selection must compile separate
pipeline states. Tile-mode flips inside a pass are not permitted; they
require a render-pass split.

**R-BACK-13.4** Pass and draw routing must be observable via
`tile_ffp_pass_count`, `portable_ffp_pass_count`,
`tile_ffp_routed_{tile,portable}_{draws,primitives,vertices}`, and fallback
reason counters for precision, unsupported state, GPU family, and mid-pass
ineligibility. While `R-BACK-13.7` is open, a non-diagnostic `auto` request
must keep `tile_ffp_pass_count` at zero; diagnostic `force` may populate tile
counters.

**R-BACK-13.5** Tile-shader FFP must remain disabled on GPU families without
programmable blending support and on any non-Apple-Silicon configuration. The
spec does not require tile-shader FFP to be available; conformance evidence
is for the portable path only.

**R-BACK-13.6** Tile-shader FFP source must be a separate generator, not a
post-hoc transform of the portable FFP MSL. The two paths share the
`FFPKeyPS` value but produce distinct MSL, distinct `MTLFunction` handles,
and distinct cache entries.

**R-BACK-13.7** A tile-stage implementation must modify exactly the samples
covered by the owning D3D9 draw and must preserve the pre-draw attachment value
for every uncovered or alpha-test-rejected sample. An attachment-wide tile
dispatch after a base-colour draw is not sufficient evidence: it must not fog
clear pixels, reprocess earlier draws, or retain a rejected draw's base colour.
Until a coverage/prior-colour mechanism passes partial-draw, overlap, and
multi-draw GPU readback equality, non-diagnostic `tile-auto` requests must fail
closed to the portable provider.

**R-BACK-13.8** Tile-stage fog and alpha-test inputs must have the same
per-fragment provenance as the portable path: the fog blend factor comes from
the owning draw's interpolated fog input, and the alpha-test operand is the
fragment's shaded alpha before any destination blend. Neither value may be
inferred from the destination attachment; a tile candidate that reads
attachment channels as fog distance or as the alpha-test operand is
correctness-invalid regardless of coverage handling, and the carrier that
transports these per-fragment values into the tile stage is part of the
promotable design (`R-BACK-13.7` evidence matrix).

---

## 14. Resource Heap Pooling

Beyond the per-resource `MTLHeap` rule in `R-BACK-5.9`, this section pins the
contract for D3D9 small-resource heap allocation policy.

**R-BACK-14.1** The backend must maintain at least three independent heap
families: private-storage textures (`D3DPOOL_DEFAULT` non-RT non-DS small
textures), shared-storage textures (`MANAGED` / `SYSTEMMEM` small textures on
unified memory), and shared-storage buffers (vertex/index buffers below the
direct-allocation threshold). Heap families must not be cross-allocated;
storage mode and usage flags must be compatible across all heap members.

**R-BACK-14.2** Heap eligibility thresholds must be configurable but must
default to values that capture D3D9's typical small-texture working set:
allocation footprint ≤ 64 KB and a usage class compatible with heap
allocation. Render targets, depth buffers, and dynamic-rename buffers must
always allocate directly, regardless of size.

**R-BACK-14.3** Heap capacity, allocation count, and eviction count must be
exposed as counters per family. A per-workload baseline must show heap
allocation absorbs the expected fraction of total `MTLTexture` /
`MTLBuffer` creates; a regression to direct allocation is observable.

**R-BACK-14.4** Heap-backed resource destruction must observe the same
deferred-destroy sequence-ID gate as direct allocations
(`R-BACK-5.6` / `R-BACK-7.3`). Heap reclamation cannot occur while any
heap-backed resource is referenced by an in-flight chunk.

---

## 15. Formal Verification Contracts (Domain-Owned)

Per `R-VERIF-41.1`, `specs/backend/` owns the formal proof and reflection
contracts for coordinate/rasterizer semantics, vertex/instancing descriptors,
sampler state, depth/stencil state, MRT blend/PSO key canonicalization, texture
storage-promotion/present/heap policies, and dual-path PSO/archive
non-interference. Legacy `R-VERIF-*` IDs are preserved unchanged; all new formal
obligations carry the independent `F-BACK-*` prefix.

### 15.1 MRT Blend, `SEPARATEALPHABLEND`, `COLORWRITEENABLE`, `MULTISAMPLEMASK` & PSO Key Canonicalization (`F-BACK-1`, `BlendMrtPsoSemantics`)

Traceability: `R-BACK-3.*`,
`formal/lean/Dxmt9Semantics/BlendMrtPsoSemantics.lean`,
`src/dxmt9/metal_base/generated/dxmt9_state_tables.generated.hpp`,
`src/dxmt9/pipeline/dxmt9_pipeline_key.cpp`,
`include/dxmt9/core_constants.hpp`.

- **F-BACK-1.1 (Idempotent canonicalization & 4-bit `colorWriteMask` masking)**:
  `canonicalizeBlendKey` MUST be idempotent, mask `colorWriteMask` to 4 bits
  (`& 0xf`), reset inactive blend ops/factors to `(Add, One, Zero)`, and collapse
  unattached RTs (`pixelFormat = 0`) (`canonicalize_blend_key_idempotent`,
  `canonicalize_blend_key_masks_write_mask_4bit`,
  `buggy_unmasked_write_mask_pso_fanout_refuted`).
- **F-BACK-1.2 (Single-source MRT/SeparateAlpha blend key resolution)**:
  `resolveBlendKey` MUST unify `makeBlendAttachmentKeysImpl` and
  `makeDirectShaderVariantKey`, produce already-canonical keys, ignore ops/factors
  when `blendEnabled = false`, and resolve `BOTHSRCALPHA`/`BOTHINVSRCALPHA`
  independently on RGB vs Alpha lanes under `SEPARATEALPHABLENDENABLE`
  (`resolve_blend_key_already_canonical`,
  `resolve_blend_key_disabled_ignores_factors_and_ops`,
  `resolve_blend_key_separate_alpha_independent_from_rgb`).
- **F-BACK-1.3 (`MULTISAMPLEMASK` & `AlphaToCoverage` gating)**:
  `multisampleMaskActive` MUST handle `sampleCount <= 1`, `2..31`, and `>= 32`
  without shift UB, and `alphaToCoverageEnabled` MUST match `ATOC`/`A2M1`/`A2M0`
  (`multisample_mask_active_exact_bounds`, `alpha_to_coverage_fourcc_policy_exact`).

### 15.2 Coordinate, Rasterization & Screen-Space Semantics (`R-VERIF-18`, `CoordSemantics`)

- **R-VERIF-18.1–18.4**: Exact rational `halfPixelFixup` commutative lift
  (`-1/H` sign & magnitude, refuting `+1/H`), clip-divide equivalence, full-screen
  quad coverage, `POSITIONT` equivalence, `VPOS` exact inversion, `CullMode` +
  `VFACE` winding polarity, scissor containment, clip-Z, and depth-bias scaling.

### 15.3 Vertex Descriptors, Instancing & Sampler State (`R-VERIF-23`, `R-VERIF-24`)

- **R-VERIF-23 (Vertex & Instancing, `VertexSemantics`)**:
  `D3DDECLTYPE 0..16` Metal vertex format mapping, `D3DSTREAMSOURCE_INDEXEDDATA`
  vs `INSTANCEDATA` per-vertex/per-instance stream stepping, and unaligned
  `RawBufferPull` MSL load safety (`R-VERIF-23.1`–`23.3`).
- **R-VERIF-24 (Sampler State, `SamplerSemantics`)**:
  Address/min/mag/mip/border mappings, `maxAnisotropy` `[1, 16]` clamping &
  `ANISOTROPIC` gating, `MIPFILTER = ANISOTROPIC` normalization, and L0 sampler
  `depthCompare` transition guard (`R-VERIF-24.1`–`24.3`).

### 15.4 Depth/Stencil, Two-Sided Stencil & Write-Predicate Soundness (`R-VERIF-33`, `DepthStencilSemantics`)

- **R-VERIF-33.1 (Two-sided stencil `D3DCULL_NONE` gate)**:
  `D3DRS_TWOSIDEDSTENCILMODE` MUST activate CCW stencil operations iff
  `twoSided && cullMode == D3DCULL_NONE (1)`
  (`effective_two_sided_stencil_requires_cull_none`,
  `buggy_twosided_stencil_ignores_cull_mode_refuted`).
- **R-VERIF-33.2 (Depth/stencil operational equivalence)**:
  When `hasDepth = false` or `D3DRS_ZENABLE = 0`, Metal MUST force
  `depthWrite = false` and `depthCompare = Always`; `translateDepthStencil` MUST
  preserve D3D9 depth/stencil test and write outcomes across CW and CCW faces
  under `MTLWindingClockwise` (`depth_disabled_forces_no_write_and_always_compare`,
  `depth_stencil_translation_preserves_d3d9`).
- **R-VERIF-33.3 (Write-effect and always-pass predicate soundness)**:
  `drawWritesStencilState` (invalid op `0 -> Keep`, CCW gated on
  `effectiveTwoSidedStencil`, 8-bit mask truncation), `stencilTestIsAlwaysPass`,
  and `depthCanWrite` MUST be sound over all 8-bit stencil states
  (`stencil_can_write_sound`, `stencil_always_pass_sound`,
  `invalid_stencil_op_zero_is_keep_and_depth_write_exact`,
  `stencil_mask_truncation_8bit`).

### 15.5 Texture Storage-Promotion Lattice, Present Policy ADT & Heap Pool Lifecycle (`F-BACK-3`, implemented — F5)

Traceability: `R-BACK-5.13`–`5.15`, `R-BACK-6.10`–`6.14`, `R-BACK-14.1`–`14.4`,
`formal/lean/Dxmt9Semantics/TexturePolicyPresentSemantics.lean` (8 core-only theorems),
`formal/tla/resources/TextureMigrationAndHeapReclaim.tla` (636 distinct states + 3 negative controls),
`src/dxmt9/metal_base/generated/dxmt9_state_tables.generated.hpp`,
`src/dxmt9/resources/dxmt9_heap_manager.mm`,
`src/dxmt9/present/dxmt9_present_policy.hpp`.

- **F-BACK-3.1 (Texture Usage/View Storage-Promotion Lattice)**:
  Texture `MTLTextureUsage` (`ShaderRead`, `RenderTarget`, `PixelFormatView`)
  and `StorageMode` promotion MUST be formalized in Lean 4 as a monotone finite
  join-semilattice (`promoteUsage(cur, req) = cur ⊔ req`), proving idempotence,
  monotonicity (never dropping an active capability bit), feedback-loop
  classification soundness (`R-BACK-5.14`), and lossless migration eligibility.
- **F-BACK-3.2 (Complementary Temporal Model for In-Flight Texture Migration)**:
  A bounded TLA+ model MUST complement `F-BACK-3.1` by proving that storage
  promotion transactions (`R-BACK-5.15`) copy live texel contents before
  publishing the promoted backing and defer retirement of the replaced backing
  past `completedSeqId`, with named negative controls for premature old-backing
  free and dropped copy.
- **F-BACK-3.3 (Present Acquire & Pacing Policy Total ADT)**:
  Drawable acquisition and present-boundary pacing (`R-BACK-6.11`–`6.14`) MUST
  be formalized in Lean 4 as a total function over
  `(PresentInterval, OverrideInterval, ForceVsync, MaxFrameLatency, Headless)`
  emitting a closed policy ADT reflected into `dxmt9_state_tables.generated.hpp`,
  proving that `IMMEDIATE` never blocks on VSync while preserving bounded frame
  latency when configured.
- **F-BACK-3.4 (`MTLHeap` Three-Tier Pool Eligibility & Deferred Reclamation)**:
  Heap-pool tier classification (`R-BACK-14.1`–`14.2`) and deferred reclamation
  (`R-BACK-14.4`) MUST be formalized (Lean 4 tier partition + TLA+ heap-slot
  retirement bound) proving that no heap backing is reclaimed while any resident
  sub-allocation has `lastUsedSeqId > completedSeqId`. *Exclusions:* Metal
  allocator fragmentation heuristics, frame-limiter wall-clock sleeps, and
  MetalFX pixel quality remain outside formal scope.

### 15.6 Dual-Path PSO Key Non-Interference & Archive Isolation (`F-BACK-4`, implemented — F8a)

Traceability: `R-BACK-3.3`, `R-BACK-3.11`–`3.12`, `R-BACK-3.15`, `R-BACK-13.3`,
`formal/lean/Dxmt9Semantics/PsoCacheNonInterferenceSemantics.lean` (8 core-only theorems),
`src/dxmt9/metal_base/generated/dxmt9_state_tables.generated.hpp`,
`src/dxmt9/pipeline/dxmt9_pipeline_key.cpp`,
`src/dxmt9/pipeline/dxmt9_pipeline_cache.mm`.

- **F-BACK-4.1 (Dual-Path PSO Key Equivalence & Completeness Non-Interference)**:
  A Lean 4 non-interference proof MUST formalize both PSO key constructors
  (`makeShaderVariantKey` and `makeDirectShaderVariantKey`) over all pipeline
  axes (shader backend `Msl`/`DirectAir`, vertex/stream layout, MRT formats &
  blend, depth/stencil format, sample count, `alphaToCoverage`, `tileFfpMode`,
  and runtime-vs-compile specialization axes) and prove:
  1. Equivalent draw states produce identical canonical keys across both paths.
  2. Any state axis that changes compiled pipeline behavior MUST strictly
     distinguish keys (non-interference: `key(s1) == key(s2) => compiledPso(s1) == compiledPso(s2)`).
  3. Inactive axes collapse canonically without PSO fanout.
- **F-BACK-4.2 (Archive Diagnostic-Variant Pollution & Backend Isolation)**:
  A Lean 4 isolation proof MUST verify that persistent `MTL4Archive` /
  `MTLBinaryArchive` admission (`R-BACK-3.11`, `R-CORE-SHADER-10.6`) strictly
  excludes diagnostic/override/debug variants from production archives and
  partitions `Msl` vs `DirectAir` archive namespaces so diagnostic or fallback
  runs can never pollute clean production keys. *Exclusions:* Metal driver
  binary archive internal hashing and disk I/O errors remain in native/GPU tests.

### 15.7 Decoupled Latest-Frame Async Presenter & Deadline/JIT Pacers (`F-BACK-6`, HedgehogWSI-inspired)

Traceability: `R-BACK-6.17`–`6.18`,
`formal/lean/Dxmt9Semantics/TexturePolicyPresentSemantics.lean`,
`formal/tla/present/AsyncLatestFrameRing.tla` (safety + weak-fair liveness + 3 named negative controls),
`src/dxmt9/metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp`,
`src/dxmt9/present/policy/dxmt9_async_present_ring.hpp`,
`src/dxmt9/present/policy/dxmt9_present_pacer.hpp`,
`src/dxmt9/present/async/dxmt9_async_presenter.{hpp,mm}`,
`src/dxmt9/present/wsi/dxmt9_presenter.mm`.

- **F-BACK-6.1 (Async Eligibility, Display-Sync & Deadline/JIT Pacer Bounds — Lean 4)**:
  `asyncPresentEligible` MUST prove that async latest-frame presentation can
  never activate unless `asyncEnabled == true` (default `True`; opt-out via
  `dxmt9.asyncPresent = False` / `DXMT9_ASYNC_PRESENT=0`), `ImmediateUnlocked`,
  uncapped, non-clock-paced, non-headless, uncaptured, and unmirrored.
  `resolvePresentLayerDisplaySync` MUST prove that async display-sync never
  leaks onto synchronous or offscreen layers. The `presentedTime` deadline
  controller functions (`computeAsyncPresentTargetVsyncNs`,
  `computeAsyncPresentSleepNs`, `stepAsyncPresentLeadNs`,
  `refineAsyncPresentPeriodNs`) MUST prove strictly-after-floor targets when
  anchored, sleep bounded by one display period, bounded lead clamping, and
  outlier rejection during period refinement.
  `stepJitPacerDelayNs` MUST prove bounded delay (`<= maxDelayNs`), immediate
  zeroing on reset/drop/non-FIFO, and bounded per-frame step-up
  (`<= curDelayNs + maxStepUpNs`).
- **F-BACK-6.2 (Latest-Frame Ring Concurrency & Supersession — TLA+ / TLC)**:
  `AsyncLatestFrameRing.tla` MUST verify `SinglePresentingSlot`,
  `SingleReadySlot`, `NoRecycleWhilePresenting`, `LatestSerialMonotone`,
  `GenerationMismatchNeverPresented`, and weak-fair liveness
  (`SubmittedEventuallyResolves`, `PresentingEventuallyFinishes`,
  `ReadyEventuallyConsumedOrRetired`), paired with 3 named negative controls
  (`.recycle-while-presenting`, `.stale-serial-overwrite`,
  `.present-stale-generation`).
- **F-BACK-6.3 (Zero-Drift Reflection & Hardware Grounding)**:
  `asyncPresentEligible`, `resolvePresentLayerDisplaySync`,
  `computeAsyncPresentTargetVsyncNs`, `computeAsyncPresentSleepNs`,
  `stepAsyncPresentLeadNs`, `refineAsyncPresentPeriodNs`, and
  `stepJitPacerDelayNs` are reflected into
  `src/dxmt9/metal_base/generated/dxmt9_pipeline_policy_tables.generated.hpp`
  with byte-exact `--check` verification and bound in
  `src/dxmt9/present/policy/dxmt9_async_present_ring.hpp`,
  `src/dxmt9/present/policy/dxmt9_present_pacer.hpp`,
  `src/dxmt9/present/async/dxmt9_async_presenter.{hpp,mm}`, and
  `src/dxmt9/present/wsi/dxmt9_presenter.mm`. *Exclusions:* Wine `winemac.drv`
  raw mouse input coalescing, WindowServer scanout jitter, and physical
  photodiode latency remain outside scope.
- **F-BACK-6.4–6.5 (Frame Interpolation Anchor-Pair Ring & Half-Refresh Pacer)**:
  See [`frame-interpolation/requirements.md`](frame-interpolation/requirements.md)
  for Lean 4 half-refresh/dual-tick proofs (`F-BACK-6.4`) and TLA+/TLC
  `PrevAnchor` safety, weak-fair liveness, and negative-control obligations
  (`F-BACK-6.5`).

### 15.8 Opt-In Same-Size Depth Backing Aliasing (`F-BACK-7`, GTA IV compatibility)

Traceability: `R-BACK-5.17`,
`formal/lean/Dxmt9Semantics/ConfigPrecedenceSemantics.lean`,
`src/util/config/generated/dxmt9_config_policy_tables.generated.hpp`,
`src/dxmt9/resources/dxmt9_resource_pool.{hpp,mm}`,
`src/dxmt9/resources/dxmt9_resource_pool_texture.mm`,
`src/dxmt9/metal/dxmt9_direct_metal_pass.mm`.

- **F-BACK-7.1 (Depth Alias Bucket Guards & Disjointness — Lean 4)**:
  `classifyDepthAliasBucket` MUST prove that disabled, non-depth, shared,
  MSAA (`sampleCount > 1`), and multi-mip (`mipLevels > 1`) resources always
  map to `.none`, and that 16-bit vs 24/32-bit depth formats never share a
  bucket. *Exclusions:* Metal driver internal depth-stencil layout and actual
  GPU precision equivalence between `D24S8` and `Depth32Float_Stencil8` remain
  in `MTL_DEBUG_LAYER=1` GPU oracle tests.
