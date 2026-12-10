# scripts/check

Validation and audit scripts. Entries are wired into Meson tests under
`tests/meson.build` unless explicitly identified as manual integration checks.

- `check_drift.sh` — invokes `tools/shader_corpus_tool.py drift` against an
  upstream vkd3d tree (test `dxmt9-drift-report`).
- `check_manifest.sh` — verifies the shader corpus `MANIFEST.toml` matches the
  filesystem (test `dxmt9-manifest-check`).
- `check_d3d9_conformance_manifest.sh` — validates the D3D9 conformance
  manifest entries point at real apps and oracles (test
  `dxmt9-d3d9-conformance-manifest-check`).
- `check_d3d9_conformance_status.py` — reads the conformance manifest and
  reports current pass/fail status (test
  `dxmt9-d3d9-conformance-status-report`).
- `verify_tla.sh` — checks the exact active DirectWireEncode, PE, queue,
  resource, lock, encoder, WSI, query and tracing suite: 37 safety + 4 progress +
  98 expected counterexamples = 139 configurations (test `dxmt9-verify-tla`).
  See `specs/verification/spec.md` for the complete inventory. Retired replay,
  final-slot, tape, session and parallel-provider models are not run.
- `check_direct_prefix_prepare.py` — pins the private suffix-prepare capability
  factory, queue guards, live identity fields and shared gate/model spellings;
  four source mutations test the structural audit itself (test
  `dxmt9-direct-prefix-prepare-binding`). This is not a C++ concurrency proof.
- `gen_pe_transition_table.py` — generates or checks the TLA translation of
  the production PE recorder transition table; `verify_tla.sh` rejects stale
  output before starting TLC.
- `gen_pe_stateblock_transition_table.py` — generates or checks the TLA
  translation of the production StateBlock serial/reference transition table;
  it also rejects enum events/actions/phases without a mapped row.
- `gen_pe_composed_tables.py` — generates or checks the TLA translations of
  the production recorder-settlement and StateBlock repeated-value tables;
  generation atomically replaces each distinct module, and
  `--verify-generation` exercises that separate-output path in a temporary
  directory. `verify_tla.sh` rejects either generated module when stale.
- `assert_perf_counters.py` — fails when expected perf counter keys are
  missing from a run JSON; intended to extend draw-uniforms coverage.
- `audit_perf_counter_table.py` — text-based audit detecting fields added to
  the `Counters` struct that are never referenced from `kCounterTable`,
  preventing silent-miss regressions in `[dxmt9-perf]` output (test
  `dxmt9-perf-counter-table-audit`).
- `audit_code_style.py` — checks baseline C/C++/ObjC++ style and boundary
  hygiene (no CRLF/trailing whitespace, no new tabs, `#pragma once`, no PE-side
  Apple/Metal includes, no unix-side `WMTMemoryPointer` dereferences; test
  `dxmt9-code-style-audit`).
- `run_clang_tidy_diff.py` — runs `.clang-tidy` across changed or specified
  C/C++/ObjC++ files, routing Darwin sources to `build/` and Windows PE sources
  to `build-win32-x64-builtin/` (`mise run lint:tidy`).
- `audit_perf_docs_sources.py` — checks changed `docs/perfomance` leaves and
  current `accepted-verdict` leaves (including on a clean tree). It parses the
  supported semicolon/comma source syntax and simple `{a,b}` expansion, then
  requires every concrete source path to exist. Historical leaves remain
  outside the default scope; an explicitly marked `outdated:` leaf records
  that legacy evidence debt instead of silently making it current.
