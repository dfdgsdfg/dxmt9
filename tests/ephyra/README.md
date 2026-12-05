# Offline Ephyra scaffold (MIT)

This opt-in discovery track calls the **production** V2 wire validator through
`dxmt9_ephyra_v2_validator`. It requires neither Wine nor Metal nor an upstream
checkout. `MANIFEST.toml` pins the external MIT Ephyra tool; this dependency-free
Rust crate is a standalone seeded PBT scaffold, **not** a vendored Ephyra engine
or an implemented coverage-guided generator optimizer. Coverage currently feeds
human-directed generator improvements through LLVM reports.

## Build and replay

Default audits use only the project's uv-owned Python launcher (no Cargo):

```sh
meson setup build
meson test -C build dxmt9-ephyra-manifest-check dxmt9-test-check-ephyra-manifest
```

Clang with LLVM source coverage is required for the optional native library:

```sh
meson setup build-ephyra -Ddxmt9_ephyra=true
meson compile -C build-ephyra dxmt9-ephyra-v2-validator-smoke
mkdir -p tests/ephyra/out
LLVM_PROFILE_FILE="$PWD/tests/ephyra/out/smoke-%p.profraw" \
  ./build-ephyra/tests/ephyra/dxmt9-ephyra-v2-validator-smoke
RUSTFLAGS="-L native=$PWD/build-ephyra/tests/ephyra -C link-arg=-Wl,-rpath,$PWD/build-ephyra/tests/ephyra" \
  LLVM_PROFILE_FILE="$PWD/tests/ephyra/out/v2-%p.profraw" \
  cargo run --offline --manifest-path tests/ephyra/Cargo.toml \
  --bin v2_validator_pbt -- 12345 10000
xcrun llvm-profdata merge -sparse tests/ephyra/out/*.profraw \
  -o tests/ephyra/out/v2.profdata
xcrun llvm-cov report build-ephyra/tests/ephyra/libdxmt9_ephyra_v2_validator.dylib \
  -instr-profile=tests/ephyra/out/v2.profdata
```

Arguments are decimal PRNG seed and case count. The runner independently builds
canonical ABI bytes, generates multi-record sparse state, empty boundary chunks,
truncations, overlapping tables/sections, invalid opcodes/counts and zero-generation
handle shapes. Expected validity comes from the generated shape, not a second
call to the validator; repeated calls additionally check determinism. No network
or external Rust crates are needed. On non-macOS Clang hosts use the corresponding
LLVM tools and shared-library suffix (the project currently configures on macOS).

## Claim boundary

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
benchmark performance. Full DirectMetalEncoder/queue integration, D3DBC/MSL
lowering and rename-ring targets remain planned. No discovery receipts/seeds are
retained yet.

## Direct state differential and budgets

`direct_state_differential` is the second active target. It compiles production
`src/dxmt9/dxmt9_direct_encode_state.cpp` and the bounded RAW predicates, not a
Metal encoder or queue. `direct_state_abi.h` exposes both session/step and sequence
APIs over fixed POD commands. The independent serial shadow stores D3D9 effective
values and immediate two-pixel color/depth/stencil attachment contents; it never
uses production dirty, coalescing, or hazard output as expected values. Every
draw compares all persistent domains and six constant banks, required dirty
coverage, and a serial open-pass canonical-owner list. FullSnapshot and sparse
flags are applied to opposite production shadows, each checked against the serial
reference (absent domains remain unchanged, not reset). Four surface/view IDs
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
mkdir -p tests/ephyra/out
LLVM_PROFILE_FILE="$PWD/tests/ephyra/out/direct-smoke-%p.profraw" \
  ./build-ephyra/tests/ephyra/dxmt9-ephyra-direct-state-smoke
RUSTFLAGS="-L native=$PWD/build-ephyra/tests/ephyra -C link-arg=-Wl,-rpath,$PWD/build-ephyra/tests/ephyra" \
  LLVM_PROFILE_FILE="$PWD/tests/ephyra/out/direct-%p.profraw" \
  cargo run --offline --manifest-path tests/ephyra/Cargo.toml \
  --bin direct_state_pbt -- 12345 5000
xcrun llvm-profdata merge -sparse tests/ephyra/out/direct-*.profraw \
  -o tests/ephyra/out/direct.profdata
xcrun llvm-cov report build-ephyra/tests/ephyra/libdxmt9_ephyra_direct_state.dylib \
  -instr-profile=tests/ephyra/out/direct.profdata \
  src/dxmt9/dxmt9_direct_encode_state.cpp
```

The driver requires at least 5,000 sequences, generates every persistent section,
ABA transitions with intervening draws, all six standalone constant banks,
coalesced and partial clears, switches, owner aliases, clean reads, reset and
mutation-free reopen. Seed and sequence index identify deterministic replays;
failures report command step and oracle error class. LLVM coverage is feedback
for generator improvement, not automatic upstream generator evolution. Building
both libraries above satisfies the crate's existing validator FFI link too.
Remove `tests/ephyra/out/` and `tests/ephyra/target/` after local runs.

Traceability: `R-VERIF-8.1`–`8.10`, `R-BACK-45.4`, `R-BACK-45.8`–`45.11`,
`DirectWireStateRefinement`, `PendingClearRefinement`. Sanitizer, live adapter
canonicalization, invalid-wire rejection, real Metal and arbitrary concurrency
remain separate gates; a passing seeded run is discovery evidence only.

## Graduate discoveries

1. Minimize a reproducer and retain its exact bytes under `tests/ephyra/seeds/`.
2. Record a `[[campaign]]` with source/tool commits, date, build flags, oracle,
   before/after coverage and discovered seeds; add a `[[seed]]` with its SHA-256,
   target/campaign IDs, kind and `graduated_to` files. Preserve full provenance
   fields from `specs/verification/requirements.md` R-VERIF-8.6.
3. Add a deterministic fixture to `tests/native/` (and a GPU oracle when needed)
   before marking a bug fixed. Its adjacent comment must contain
   `[ephyra-provenance]`, `campaign_id: ...`, `seed: tests/ephyra/seeds/...`,
   and `seed_sha256: ...`. The audit checks both link directions and seed parity.
4. Worst-case performance seeds may set `perf_corpus = true` only when registered
   with a `dxmt9-bench` workload carrying the same provenance. Counter verification
   and timing are separate passes; timing uses clean release/O3 binaries without
   coverage, sanitizers or differential observers. Native results do not replace
   supervised wild ABBA promotion evidence (`R-BENCH-8.1`–`8.5`).

Raw profiles, Cargo outputs and campaign logs are ignored scratch in `out/` and
`target/`; remove them after use. Never commit unminimized dumps or raw profiles.
