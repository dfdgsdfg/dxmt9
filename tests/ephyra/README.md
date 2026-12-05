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
benchmark performance. Direct-wire differential/budgets, D3DBC/MSL lowering and
rename-ring targets remain planned. No discovery receipts/seeds are retained yet.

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
