# Offline Ephyra scaffold (MIT)

The [target registry](MANIFEST.toml) lists the optional native C ABI adapters,
requirements and exclusions. The standalone Rust drivers generate seeded cases
without external crates, Wine, GPU execution or an upstream checkout. The
registry pins the external MIT Ephyra reference. LLVM reports guide manual
generator changes. See [generated checks and cost search](../../../specs/verification/spec.md#generated-implementation-checks)
for evidence limits and [test rules](../../../agents/rules/test.rules.md) for triage.

## Build and replay

Default audits use only the project's uv-owned Python launcher (no Cargo):

```sh
meson test -C build dxmt9-ephyra-manifest-check dxmt9-test-check-ephyra-manifest
```

Run from the repository root with Clang and LLVM source coverage. Configure
each build directory once. The Rust library declares all adapter links, so
build the entire Ephyra suite before selecting an individual driver.

```sh
meson setup build-ephyra -Ddxmt9_ephyra=true
mkdir -p tests/verification/fuzz/out
LLVM_PROFILE_FILE="$PWD/tests/verification/fuzz/out/smoke-%p.profraw" \
  meson test -C build-ephyra --suite ephyra --print-errorlogs
RUSTFLAGS="-L native=$PWD/build-ephyra/tests/verification/fuzz -C link-arg=-Wl,-rpath,$PWD/build-ephyra/tests/verification/fuzz" \
  LLVM_PROFILE_FILE="$PWD/tests/verification/fuzz/out/unit-%p.profraw" \
  cargo test --offline --manifest-path tests/verification/fuzz/Cargo.toml
RUSTFLAGS="-L native=$PWD/build-ephyra/tests/verification/fuzz -C link-arg=-Wl,-rpath,$PWD/build-ephyra/tests/verification/fuzz" \
  LLVM_PROFILE_FILE="$PWD/tests/verification/fuzz/out/v2-%p.profraw" \
  cargo run --offline --manifest-path tests/verification/fuzz/Cargo.toml \
  --bin v2_validator_pbt -- 12345 10000
xcrun llvm-profdata merge -sparse tests/verification/fuzz/out/v2-*.profraw \
  -o tests/verification/fuzz/out/v2.profdata
xcrun llvm-cov report build-ephyra/tests/verification/fuzz/libdxmt9_ephyra_v2_validator.dylib \
  -instr-profile=tests/verification/fuzz/out/v2.profdata
```

Meson runs the C smokes, registry checks and an opt-in native search replay.
Cargo tests run named Rust
examples. Use `cargo run --bin …` to execute the selected driver loop. Use a
fresh profile prefix for each coverage comparison. Replay with the same
source, seed and case count, preserving the original case index and failure
step. A generated case index is local to that generator revision.

All drivers reject zero cases and require observed outcomes. The counters
listed in each driver's `require_hits!` call must all be positive, including
shader rejection, ring reuse and queue retirement in their respective targets.
The V2 driver requires all ten input shapes.
The encoder requires all three commit policies, a clean drawing sequence,
a RAW split, a commit and a checked fault. Query campaigns require successful
BEGIN/END, a contribution, a FLUSH poll and ready, failed and pending reads.
Each minimum is one actual hit. Short runs can miss these minima.

The encoder and query drivers save failed checks under `tests/verification/fuzz/out/`.
Their `dxmt9-v1` traces contain decimal C ABI fields in execution order, including
chunk cuts and fault ordinal or completion actions. Each starts from fresh state.
The last comment records the first result and isolated recheck. Replay checks
the property again without generating earlier cases. Save a normal case with
a zero-based index and a new path, using the same build environment as above.

```sh
export RUSTFLAGS="-L native=$PWD/build-ephyra/tests/verification/fuzz -C link-arg=-Wl,-rpath,$PWD/build-ephyra/tests/verification/fuzz"
export LLVM_PROFILE_FILE="$PWD/tests/verification/fuzz/out/replay-%p.profraw"
cargo run --offline --manifest-path tests/verification/fuzz/Cargo.toml --bin query_lifecycle_pbt -- 12345 10000 --save-case 5 tests/verification/fuzz/out/query.trace
cargo run --offline --manifest-path tests/verification/fuzz/Cargo.toml --bin query_lifecycle_pbt -- --replay tests/verification/fuzz/out/query.trace
```

| Driver under `src/bin/` | Useful observation |
|---|---|
| `v2_validator_pbt` | Wire acceptance and pre-effect rejection |
| `direct_state_pbt`, `direct_encoder_pbt`, `direct_binding_shadow_pbt`, `pass_store_elision_pbt` | Effective state, visible effects, bindings and attachment decisions |
| `pe_recorder_stateblock_pbt`, `query_lifecycle_pbt` | Recorder transitions and query contributions. Use `dxmt9-pe-query-stall-prop-spec` for PE submission policy |
| `buffer_rename_ring_pbt`, `resource_lifetime_reclaim_pbt` | Hazard handling and retirement |
| `present_wsi_tokens_pbt`, `queue_mipmap_tracing_pbt` | Latency policy, simulated presenter IDs and bounded queue, mipmap and tracing transitions |
| `d3dbc_msl_lowering_pbt` | Shader translation observations |

Arguments are decimal PRNG seed and case count. The validator independently builds
canonical ABI bytes, generates multi-record sparse state, empty boundary chunks,
truncations, overlapping tables/sections, invalid opcodes/counts and zero-generation
handle shapes. Expected validity comes from the generated shape, not a second
call to the validator; repeated calls additionally check determinism. No network
or external Rust crates are needed. On non-macOS Clang hosts use the corresponding
LLVM tools and shared-library suffix (the project currently configures on macOS).

## Validator claim boundary

Traceability: `R-VERIF-8.1`–`8.10`, `R-BACK-2.9`–`2.10`, `R-BACK-45.5`,
`WireObjectRegistry.tla`. The C ABI reports valid/rejected, the production typed
error ordinal, rejection-without-published-import-spans, and input-size work
units (`steps = bytes + 1`). **Steps are not measured internal validator work**.
The production duplicate-handle scan is pairwise; a general linear validation
cost bound is not established. No runtime source instrumentation was added.

`ub_check = 0` means UB was not measured, not that UB was proved absent. For a
sanitizer gate configure the optional build with `-Db_sanitize=address,undefined`
and arrange sanitizer runtime linkage for the Rust host (or use the C smoke).
Rejection happens before any retain/lease/backend API: those APIs are absent
from this target. A well-formed but obsolete nonzero generation requires the live
registry ingress target and cannot be classified stale by wire validation alone.

These tests do not prove C++ memory ordering, scheduling, concurrency/liveness,
Metal behavior, GPU pixels, exhaustive correctness, linear execution cost, or
benchmark performance. See the registry for each target's narrower exclusions.

## Direct state differential and budgets

`direct_state_differential` compiles production
`src/dxmt9/metal/dxmt9_direct_encode_state.cpp` and the bounded RAW predicates, not a
Metal encoder or queue. `direct_state_abi.h` exposes both session/step and sequence
APIs over fixed POD commands. The independent serial shadow stores D3D9 effective
values and immediate two-pixel color/depth/stencil attachment contents; it never
uses production dirty, coalescing, or hazard output as expected values. Every
draw compares all persistent domains and six constant banks, required dirty
coverage, and a serial open-pass canonical-owner list. Both production shadows
receive the same sparse updates. Their agreement alone cannot establish
correctness. The independent reference preserves absent domains. Four surface/view IDs
map to each canonical owning texture, including owner zero.

The deterministic budget scopes only production apply calls. Test-dylib C++
`new`/`new[]` hooks (ordinary and over-aligned) count warm heap allocations;
a cold positive control verifies the counter before accepting zero. Direct libc
`malloc` calls are outside this C++ allocation hook; this is not a universal
allocator audit. Dirty constant intervals must contain writes and may only widen
between draws; stream/texture/sampler slot masks must include mutations. Reopening
without mutations must restore all encoder dirtiness. Clear checks preserve
unrequested D24S8 aspects and untouched pixels across partial/scissored clears,
RT/DS switches, barriers, and preserved chunk ends. These are bounded fake
attachment values, not GPU pixels. No bind-count, queue/fallback, or timing
budget is claimed for this state-only target.

```sh
meson compile -C build-ephyra dxmt9-ephyra-direct-state-smoke dxmt9-ephyra-v2-validator-smoke
mkdir -p tests/verification/fuzz/out
LLVM_PROFILE_FILE="$PWD/tests/verification/fuzz/out/direct-smoke-%p.profraw" \
  ./build-ephyra/tests/verification/fuzz/dxmt9-ephyra-direct-state-smoke
RUSTFLAGS="-L native=$PWD/build-ephyra/tests/verification/fuzz -C link-arg=-Wl,-rpath,$PWD/build-ephyra/tests/verification/fuzz" \
  LLVM_PROFILE_FILE="$PWD/tests/verification/fuzz/out/direct-%p.profraw" \
  cargo run --offline --manifest-path tests/verification/fuzz/Cargo.toml \
  --bin direct_state_pbt -- 12345 5000
xcrun llvm-profdata merge -sparse tests/verification/fuzz/out/direct-*.profraw \
  -o tests/verification/fuzz/out/direct.profdata
xcrun llvm-cov report build-ephyra/tests/verification/fuzz/libdxmt9_ephyra_direct_state.dylib \
  -instr-profile=tests/verification/fuzz/out/direct.profdata \
  src/dxmt9/metal/dxmt9_direct_encode_state.cpp
```

The driver requires at least 5,000 sequences, generates every persistent section,
ABA transitions with intervening draws, all six standalone constant banks,
coalesced and partial clears, switches, owner aliases, clean reads, reset and
mutation-free reopen. Seed and sequence index identify deterministic replays;
failures report command step and oracle error class. LLVM coverage is feedback
for manual generator improvement. Rebuild the suite after adapter changes.

Traceability: `R-VERIF-8.1`–`8.10`, `R-BACK-45.4`, `R-BACK-45.8`–`45.11`,
`DirectWireStateRefinement`, `PendingClearRefinement`. Sanitizer, live adapter
canonicalization, invalid-wire rejection, real Metal and arbitrary concurrency
remain separate gates; a passing seeded run is discovery evidence only.

## Direct encoder differential and cost budgets

`direct-encoder` links the production portable encoder core, direct state and
wire slab storage directly. Its POD C ABI constructs bounded V2 programs before
the measured call and reuses `benchmarks/direct_wire_reference.hpp`:
`FakeMetalBackendOps` records actual draws/effects, while `SerialReferenceOracle`
interprets the identical chunk independently with immediate aspect clears.
Observations include complete effective draw-state/payload digests, attachment
contents at each draw/control boundary, all six surface operations, query,
readback, Present and successful tail. Final attachment memory is also compared.
A separate symbolic owner/pass list checks RAW split counts, including adjacent
RT/DS view aliases. Persistent state and symbolic contents survive chunk ends.

`direct_encoder_pbt` generates three-chunk A/B/A constant sequences, all 21
active opcodes, partial/scissored and fused/flush clears, target switches,
UP/indexed-UP/TriangleFan payloads, shader changes, clean and aliased reads,
all three commit policies and caps including zero. The first 30 cases sweep
every backend failure ordinal with a committed-prefix policy: visible events
must be an exact serial prefix, tails must be zero, and prefix draining is
required iff a prefix committed. No retry or compatibility path is present.
The fake sink's float-bank equality is IEEE equality, so generated float bits
exclude NaNs (NaN bit-equivalence is not tested).

Preparation, reference interpretation and test-recorder capacity warming are
outside the allocation window. A persistent independent warm encoder executes
the same programs; the measured encoder is never copied (its thread ownership
is noncopyable). Calibrated ordinary/over-aligned C++ allocation hooks count
the entire `encodeWireChunk`, including the reserved fake recorder: budget **0**.
Direct libc allocation is not hooked. Linear deterministic envelopes bound
passes by twice record count, draws/fused clears by record count, and commits
by record count plus one. These are broad architectural bounds, not optimal
bind counts or proof of minimal pass splitting; exact RAW splits are checked
separately. The runner reports the worst pass-plus-sub-CB cost and replay seed /
case, not elapsed-time performance. Failure codes, chunk/observation index and
structured program dumps support deterministic manual reduction; no automated
upstream Ephyra minimizer or coverage evolution is claimed.

```sh
meson compile -C build-ephyra dxmt9-ephyra-direct-encoder dxmt9-ephyra-direct-encoder-smoke
RUSTFLAGS="-L native=$PWD/build-ephyra/tests/verification/fuzz -C link-arg=-Wl,-rpath,$PWD/build-ephyra/tests/verification/fuzz" \
  LLVM_PROFILE_FILE="$PWD/tests/verification/fuzz/out/encoder-%p.profraw" \
  cargo run --offline --manifest-path tests/verification/fuzz/Cargo.toml \
  --bin direct_encoder_pbt -- 12345 5000
xcrun llvm-profdata merge -sparse tests/verification/fuzz/out/encoder-*.profraw \
  -o tests/verification/fuzz/out/encoder.profdata
xcrun llvm-cov report build-ephyra/tests/verification/fuzz/libdxmt9_ephyra_direct_encoder.dylib \
  -instr-profile=tests/verification/fuzz/out/encoder.profdata \
  src/dxmt9/metal/dxmt9_direct_metal_encoder_core.cpp
```

Observed seed 12345: **5,000 sequences / 15,000 chunks / 495,000 records /
105,000 draws**, **1,010 fault checks**, **0 warm allocations**, **0 compiler
warnings**. Worst cost is case 5: 24 opened passes + 24 committed sub-CBs = 48
for 99 records. LLVM core coverage is **220/223 lines (98.65%)**, 164/179
regions (91.62%), 131/156 branches (83.97%), and 6/6 functions. All three C
smokes and Cargo compilation/tests pass, including the empty-chunk/input-reject
unit test; the PBT binary is run explicitly. The source baseline is
`1b4fbccfef8f36bd10255e02616f0b76d11d74dc`; this is a local seeded campaign,
not a retained discovery receipt or graduated counterexample. No production,
native reference, queue, Metal, bridge or benchmark files are changed.

Traceability: `R-BACK-45.6`–`45.11`, `R-VERIF-8.6`–`8.10`,
`DirectWireStateRefinement` and `DirectWireEncodeLifecycle`. The portable core
has no `ChunkSlot`/legacy replay dependency, but live queue activity, ingress
validation, real attachment canonicalization, exact Metal bind budgets,
sanitizers, C++ memory order, concurrency/liveness, driver behavior and GPU
pixels remain separate gates. Instrumented cost counters are not benchmarks.

## Search DirectWire costs

Build the opt-in encoder adapter first. Choose a new output directory per run.

```sh
meson compile -C build-ephyra dxmt9-ephyra-direct-encoder
bash scripts/run_python.sh tests/verification/hunt/hunt_ephyra.py --seed 12345 --cases 64 --out tests/verification/fuzz/out/search
bash scripts/run_python.sh tests/verification/hunt/hunt_ephyra.py --replay tests/verification/fuzz/out/search/report.json
```

The [search driver](../hunt/hunt_ephyra.py) builds one V2
chunk with a bound color surface and 4–32 draws. Each reads an alias (`A`)
or distinct owner (`D`), optionally after a full (`C`) or partial (`P`) clear.
The validator and serial oracle check each policy from fresh state. A bare
alias after the first draw must split the active pass. Each campaign needs
at least four inputs and one clean case, split case, feedback mutation and
positive commit delta. After two controls the driver interleaves fresh
inputs with mutations of the highest score retained for each objective.

The scores are RAW splits per draw with commits off and extra commits per
draw under PerRenderPass versus Off. Greedy deletion and clear removal must
preserve the grammar and a score of at least `min(original, 3/4)`. The report
retains the parents, original bytes, counts and reduction thresholds.
Replay verifies the original bytes and reduced files against their digests,
checks the oracles and compares both counter sets. A reproduced violation
still returns a failing exit status. Incomplete campaigns cannot graduate.

Use the local output manifest for loader checks. The [registered seeds](MANIFEST.toml)
have a [separate native check](../../../scripts/check/check_bench_seeds.py). Coverage
fields on this campaign count scenario hits. Timing, GPU behavior and
coverage-guided mutation are outside this search.

## Search temporal schedules

Use the opt-in build above. The [runner](../hunt/hunt_temporal.py)
uses the same instrumented adapters as the seeded drivers. All outputs go
to a new directory. No Rust process, Wine or GPU is needed for this lane.

```sh
meson test -C build-ephyra --suite ephyra --print-errorlogs
bash scripts/run_python.sh tests/verification/hunt/hunt_temporal.py --target query --seed 12345 --cases 128 --out tests/verification/fuzz/out/query-search
bash scripts/run_python.sh tests/verification/hunt/hunt_temporal.py --replay tests/verification/fuzz/out/query-search/report.json
```

For an end-to-end model check, supply a local TLC jar. The runner copies the
model and configurations, checks safety and progress, then requires four
named violations from deliberately faulty configurations. It projects the
supported TLC states into actions and replays each with the ordinary native
adapter and the matching test mutation. Replay needs the saved `tlc/` directory.

```sh
bash scripts/run_python.sh tests/verification/hunt/hunt_temporal.py --tlc-jar "$TLA2TOOLS_JAR" --out tests/verification/fuzz/out/query-tlc
bash scripts/run_python.sh tests/verification/hunt/hunt_temporal.py --replay tests/verification/fuzz/out/query-tlc/report.json
```

| Target | Ordered work and cost |
|---|---|
| `query` | Train one pending FLUSH, reissue END, vary 1–24 actions, then offer FLUSH, Submit, Complete and Read. Compare grouped and disabled hints. Score the grouped issue on records to first publication, pending polls, records from completion to observation, and repeated requests. |
| `queue` | Vary enqueue batches. Count commands between FIFO admission and encoding and require a full drain. |
| `resource` | Check denied reclamation before the completion waterline, then vary the number of other reclaim probes before slot zero. |
| `present` | Apply the production ordinal boundary at latency three with controlled retirement. Sum outstanding ordinals after each admission and service opportunity. |
| `buffer` | Vary completion placement across DISCARD, draw and commit. Count fresh backings with the adapter's byte and reuse checks enabled. |
| `stream` | Vary dynamic VB and IB lock sizes, wrap and retirement. Count excess fresh backings and hazard seals per lock. |
| `pass` | Change RT0 and depth attachments, clear and draw. Count extra passes and retained depth/stencil aspects per action across chunk cuts. |
| `sfiv` | Interleave UP draws and stream-zero rebinds. Count extra full buffer binds and binding writes per draw across encoder restarts. |
| `3dmark05` | Vary indexed draw stream slots, offsets and buffer identity. Count the same two binding costs. |
| `3dmark06` | Switch RT0 and depth, then exercise color-only and color-plus-depth clears. Count extra passes and retained aspects across chunk cuts. |

The four service schedules use 4–8 work items. `Hold` delays service and
`Release` makes it available. Compare the excess count per item with eager
service on the same work. These are controlled schedules, not measured waits.
The query adapter separates the request, publication, submission, completion
and read. Its [monitor](../hunt/query_monitor.py) checks each
event against an ordered reference. A pending prefix stays outstanding.
Reset or reissue cancels the old obligation. Only the specific TLC stutter
with no enabled Submit, Complete or Read witnesses the lost-progress control.

At least 12 cases must exercise fresh and retained parents, zero and positive
costs, and each metric's feedback path. Query controls cover accepted and
declined requests, paused groups and repeated polls. Order-preserving deletion
keeps the work bounds and at least three quarters of each winning score.
The report records the original and reduced inputs, observations, raw counts,
source and binary identity. A property failure stops scoring and records the
first divergence and isolated replay. Reproducible failures are reduced only
when the same property and outcome survive. Replay verifies the concrete winners
and reductions. Preserve these reports locally. They cannot be
loaded as DirectWire V2 benchmarks.

### Physical pass fallback

`pass_store_elision_pbt` exercises the production wire decoder in
`predictEagerDsDiscardWithStatus`. The independent store simulator
poisons discarded depth and stencil and checks reloads against the
always-store reference. Opcode 8 sets the sRGB write state. Opcode 4
binds a texture to slot zero. Values 1 and 2 can alias color owners,
3 and 4 can alias depth owners, 5 is unrelated and 0 explicitly unbinds
the slot. Both sRGB directions, an unchanged mode, inherited aliases
and replacement before a draw have deterministic controls.

After the [build steps](#build-and-replay), run the focused tests and
two deterministic streams from the repository root.

```sh
export RUSTFLAGS="-L native=$PWD/build-ephyra/tests/verification/fuzz -C link-arg=-Wl,-rpath,$PWD/build-ephyra/tests/verification/fuzz"
export LLVM_PROFILE_FILE="$PWD/tests/verification/fuzz/out/elision-%p.profraw"
cargo test --offline --manifest-path tests/verification/fuzz/Cargo.toml --bin pass_store_elision_pbt
for seed in 12345 987654; do
  cargo run --offline --manifest-path tests/verification/fuzz/Cargo.toml \
    --bin pass_store_elision_pbt -- "$seed" 50000 || exit 1
done
```

The native encoder tests exercise the 512-record cap, the last vertex
sampler, short slabs, query fallback, DAG exhaustion and the distinction
between an absent and an omitted stencil aspect. The GPU tests check
pixels and sample totals. Preserve original temporal reports on a model
change. Generate new reports with the same seed and profile, check
inputs, hits and winners against the previous reports and replay the new
reports with model and binary checks enabled.

### Queued pass replay

Add `--queued-encoder` to a new `pass` or `3dmark06` campaign to replay
every generated input through the production encoder and a symbolic
attachment store. Build the native test as well as the Ephyra adapter.

```sh
meson compile -C build dxmt9-cross-chunk-render-graph-prop-spec
meson compile -C build-ephyra dxmt9_ephyra_pass_store_elision
mkdir -p tests/verification/fuzz/out
work=$(mktemp -d tests/verification/fuzz/out/queued-XXXXXXXX)
for target in pass 3dmark06; do
  profile=3dmark06
  if [ "$target" = pass ]; then profile=cop-pass; fi
  scripts/run_python.sh tests/verification/hunt/hunt_temporal.py \
    --target "$target" --seed 12345 --cases 1024 --queued-encoder \
    --workload-profile "tests/verification/generators/profiles/$profile.json" \
    --out "$work/$target" || exit 1
  scripts/run_python.sh tests/verification/hunt/hunt_temporal.py \
    --replay "$work/$target/report.json" || exit 1
done
```

Each input starts with a draw. A `+cut` starts a new chunk **before**
the marked action. For each row of `queued_cost.rows` compare the following
policies on identical draws and clears.

| Lane | Queued chunks visible | Pass closure |
|---|---|---|
| `whole` | Single chunk | Ignore all cuts |
| `closed` | No | Close at every cut |
| `queued` | Yes | Force close at every cut |
| `carry` | Yes | Permit uninterrupted carry |
| `late` | Yes | First permit carry, then finish the deferred pass at each cut |
| `middle` | Yes | Force close after the second chunk if another follows |
| `blind_carry` | No | Permit uninterrupted carry |

The native test compares each load with a store-all reference before the
next clear can hide a lost value. It checks final memory, draw count and
effective stores. The [batch reader](../hunt/queued_pass_cost.py)
retains each lane's pass count and color, depth and stencil stores.
`check_budget` independently computes the following costs for this grammar.

- Begin with a draw to RT0 and DS0. Every action ends with a draw.
  Each clear or target switch adds one pass. A forced cut adds another
  pass only before a plain `Draw`. The second cut is the only one forced
  in `middle`.
- Begin each aspect's store budget at the pass count. Subtract one for
  every full clear of that aspect on a previously drawn attachment.
  `Back` selects RT0 and clears depth and stencil on the current DS.
  `Offscreen` selects RT1 and clears all three aspects. `Rect` partially
  clears depth and stencil and kills no store. `Color` clears only color.
  `ColorDepth` preserves stencil.
- `whole`, `queued`, `carry`, `late` and `middle` must hit all four budgets
  exactly. The two blind policies must always match the pass count.
  With cuts they may store more than the minimum when the overwrite is
  hidden. A value below the minimum fails in every lane.

These checks run after the usual search and leave winner selection unchanged.
The report records the executable digest, input digest and model hashes.
Replay uses the local build by default. Supply `--queued-encoder PATH` to
select a different native test binary. Each row must reproduce after a
rebuild. No Metal device or game is needed for these checks.

The [reduced witness](seeds/queued-pass-20261216.json) comes from CoP
profile projection 13 and perturbation 14. An intervening draw reloads depth
before a full clear. A forced close must preserve it. The default
`dxmt9-direct-wire-metal-oracle-spec` checks the same case with GPU
readback. The placement of the cut and flush is synthetic.
An additional cost witness is `Draw+cut, Back+cut`. At the second cut a
visible full clear can eliminate two stores. Insert a draw before that
clear and both stores are needed. Query fallback and shifted record limits
have separate native fixtures outside these two action alphabets.

### Workload profiles

Use [workload-hunt](../../../agents/skills/workload-hunt/SKILL.md) to run the
portable campaigns. Pass `--workload-profile FILE` to a new `query`,
`stream`, `pass`, `sfiv`, `3dmark05` or `3dmark06` hunt.
Replay checks the embedded profile digest, regenerates
the projected and perturbed inputs and verifies their paired counters.
Unprofiled hunts need no game data.

The [CoP provenance manifest](../generators/profiles/PROVENANCE.json)
pins the three portable profile files, their generators and the five reviewed
procedures. The [benchmark manifest](../generators/profiles/BENCHMARKS.json)
records seven decompilations and one instruction range across three executables.
Bundled campaigns save a `workload_provenance` reference. The
manifest hashes exact file bytes while `workload_sha256` hashes canonical
JSON for replay. Custom copies stay independent. The ordinary temporal
tests check profile drift and inspect the Git index for misplaced raw
artifacts. See [evidence checks](../../../agents/skills/workload-hunt/SKILL.md#check-or-refresh-evidence)
for the optional private archive verification.

The [benchmark generator](../generators/benchmark_workloads.py)
accepts 1–16 patterns of 4–8 actions, covering all action kinds for that title.
Order, resource IDs, offsets, draw counts and cuts are synthetic. Each
perturbation inserts one `+cut` before an action. The eager lane ignores
cuts. The scheduled lane ends and reopens the encoder or commits the chunk.

- `sfiv` places `UP` draws in successive 64-byte slices of one upload buffer.
  `Stream` and `StreamOffset` draw from a separate stream-zero buffer at offsets
  0 and 64. Check that a UP draw replaces the prior stream-zero binding.
  The reference separately attributes full binds to UP draws after checking
  the total bind, offset and skip counts against the native adapter.
- `3dmark05` uses `Indexed` and `IndexedOffset` at offsets 0 and 64.
  `IndexedOther` switches buffers and `IndexedPair` uses the first buffer
  plus a second slot. The shadow adapter observes the stream state at a
  draw. Index contents, strides and vertex fetch are outside this model.
- Both binding targets start with an empty encoder. A cut before the first
  binding has no effect. The reference tracks each slot until the encoder
  ends. A new handle requires a full bind, a changed offset requires one
  offset write and exact repeats skip both. Compare the full binds and
  the sum of both kinds of writes against the native counts.
- `3dmark06` begins with live depth. `Draw`, `SwitchRT` and `SwitchDS` reuse
  or change the attachments. `Color` and `ColorDepth` use zero rectangles and
  masks 1 and 3. Only the second allows depth discard within a chunk.
  Neither permits stencil discard. Score missed depth discards separately
  as the number of `ColorDepth` actions minus native depth discards.
  The native pass adapter checks the
  result against a store-all reference.

#### Compare a capture's workload shape

`hunt_temporal.py --shape-capture` reads a benchmark-run descriptor such as
`experiments/output/benchmarks-h041-1216-ec8fc215/sfiv.json`, follows its
`output` to `result.json`, and records hashes for that result and `dxmt9.log`.
It compares only mapped aggregate dimensions. SFIV shared-UP draw share and
3DMark05 indexed draw share have direct counters. Clear, attachment, stream-offset and
CoP query-retry submixes remain `unknown` where the capture does not identify
the reviewed action. Reports include per-dimension coverage, absolute error,
unknown actions, paired synthetic adapter counts and capture completeness.
The per-process PE command-stream and indexed-constant snapshots can cover
different windows from the host counters. The report keeps these separate,
including any launcher and FEX metadata. A suite descriptor with an adjacent
`inputs.json` also checks the benchmark executable against the reviewed
module for SFIV and 3DMark. CoP's reviewed module is a separate renderer DLL.
The action mix cannot establish relative timing.

```sh
mkdir -p tests/verification/fuzz/out
bash scripts/run_python.sh tests/verification/hunt/hunt_temporal.py \
  --target sfiv --seed 12345 --cases 128 \
  --workload-profile tests/verification/generators/profiles/sfiv.json \
  --shape-capture experiments/output/benchmarks-h041-1216-ec8fc215/sfiv.json \
  --shape-guide --out tests/verification/fuzz/out/sfiv-shape
bash scripts/run_python.sh tests/verification/hunt/hunt_temporal.py \
  --replay tests/verification/fuzz/out/sfiv-shape/report.json
```

`--shape-guide` uses the captured SFIV `draw_shared_up_calls / draw_calls`
share to choose the nearest representable count in a 4–8-action pattern.
Inline UP frequency is unknown. The remaining `Stream` versus `StreamOffset`
split and order stay synthetic. A successful SFIV capture with a launcher
timeout after the score screen remains partial. Failed captures cannot
guide the generator. For 3DMark05, 3DMark06 and CoP, pass
the corresponding descriptor (`05-gt1.json`, `06-gt1.json` or `cop-day.json`)
with the matching target and profile, omitting `--shape-guide`. CoP captures
can be compared with `query`, `stream` or `pass` projections. Aggregate query,
lock and render counters are surfaced while unmeasured histories stay unknown.

The [R2 generator](../generators/cop_workloads.py) accepts 4–8
actions per pattern. These templates exercise reviewed control flow with
synthetic sizes, ordering and handoffs. They have no measured weights.

- `stream` uses `VB1` through `VB4` and `IB1` through `IB4`. The suffix counts
  four-byte surrogate vertices or two-byte indices in separate 16-byte
  buffers. Skip one stride before a vertex append. Wrap on exact fit or
  overflow. Each lock feeds one draw. Compare immediate commit and retirement
  with deferred service. A perturbation adds `+retire` after one draw.
  The adapter verifies in-flight bytes. The reference counts live versions,
  idle reuse and seals across both streams.
- `pass` starts with a draw and live depth. `Back` and `Offscreen` bind RT0
  and shared depth, clear depth and stencil (also color for `Offscreen`),
  then draw. `Draw` reuses the bindings. A perturbation adds `+cut` before
  one action. Exploration also changes RT or depth independently and tries
  partial rectangle clears. The native adapter compares depth/stencil
  contents with a store-all reference. Each pass offers two aspect stores.
  Subtract eager discards to count retained aspects in this model.
  The report's `eager` lane has no cuts and `scheduled` honors them.

The [profile builder](../generators/query_profile.py) represents
an occlusion GetData FLUSH loop as weights indexed by pending calls before
success. A null `capture` marks synthetic weights. For the CoP probe, filter
by issue frame, track the last two ENDs per object, generation and epoch
including pre-window history, and keep resolved issues with a recent stall.
This models the harness training condition even when hints were disabled.
Of 47,710 resolved issues, 2,639 qualified. Of these, 624 succeeded on the
first call, one had two pending calls and 2,014 exceeded the cap of 20.
Counts above the cap collapse into the last bucket.

Starting at zero-based case 13, each complete pair six cases apart projects
one input and perturbs its draw or handoff. Cover each populated bucket or
template once before sampling. Use at least `9 + 6 * pattern_count` cases.
The controls, fresh schedules and cost feedback remain active.

For queries the assumed Draw, Submit and Complete placements test a possible grouped
cut. Only the retry pattern comes from the app. The disabled lane may need
the terminal drain. Neither the simulated pending count nor the maximum
across mutants estimates the app's wait time.

## Graduate discoveries

First classify the finding. For a harness mismatch, verify the expected
effect against the owning contract and retain a test of the corrected oracle.
For example, a draw after a color-write mask change requires pipeline
invalidation. Requiring unrelated vertex constants would report a false
failure. An implementation defect or a reproducible stress workload follows
the [verification requirements](../../../specs/verification/requirements.md#8-optional-property-testing-fuzzing-and-cost-search)
and the steps below.

1. Minimize a reproducer and retain its exact bytes under `tests/verification/fuzz/seeds/`.
2. Record a `[[campaign]]` with source/tool commits, date, build flags, oracle,
   before/after coverage and discovered seeds; add a `[[seed]]` with its SHA-256,
   target/campaign IDs, kind and `graduated_to` files. Preserve full provenance
   fields from `specs/verification/requirements.md` R-VERIF-8.6.
3. Add a deterministic fixture to `tests/native/` (and a GPU oracle when needed)
   before marking a bug fixed. Its adjacent comment must contain
   `[ephyra-provenance]`, `campaign_id: ...`, `seed: tests/verification/fuzz/seeds/...`,
   and `seed_sha256: ...`. The audit checks both link directions and seed parity.
4. Worst-case performance seeds may set `perf_corpus = true` only when registered
   with a `dxmt9-bench` workload carrying the same provenance. Counter verification
   and timing are separate passes; timing uses clean release/O3 binaries without
   coverage, sanitizers or differential observers. Native results do not replace
   supervised wild ABBA promotion evidence. Check
   [comparison eligibility](../../../specs/benchmarks/spec.md#comparison-eligibility)
   before interpreting a timing delta.

Raw profiles, Cargo outputs and campaign logs are ignored scratch in `out/` and
`target/`; remove them after use. Never commit unminimized dumps or raw profiles.
