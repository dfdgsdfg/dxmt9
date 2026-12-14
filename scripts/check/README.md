# scripts/check

Validation and audit scripts. Entries are wired into Meson tests under
`tests/meson.build` unless explicitly identified as manual integration checks.

- `check_drift.sh` — invokes `scripts/tools/shader_corpus_tool.py drift` against an
  upstream vkd3d tree (test `dxmt9-drift-report`).
- `audit_shader_agx.py` — offline Apple GPU binary shader inspection/audit
  for `tests/native/shader/` (`dxmt9-shader-agx-audit`).
- `audit_backend_escape_surface.py` — static/no-gputrace preflight for
  winemetal bridge vs dxmt9 draw-route and shader-emitter support.
- `check_manifest.sh` — verifies the shader corpus `MANIFEST.toml` matches the
  filesystem (test `dxmt9-manifest-check`).
- `check_d3d9_conformance_manifest.sh` — validates the D3D9 conformance
  manifest entries point at real apps and oracles (test
  `dxmt9-d3d9-conformance-manifest-check`).
- `check_d3d9_conformance_status.py` — reads the conformance manifest and
  reports current pass/fail status (test
  `dxmt9-d3d9-conformance-status-report`).
- `verify_tla.sh` — checks the exact active DirectWireEncode, PE, queue,
  resource, lock, encoder, WSI, query and tracing suite: 78 safety + 4 progress +
  192 expected counterexamples = 274 configurations (test `dxmt9-verify-tla`).
  See `specs/verification/spec.md` for the complete inventory.
## TLA+ Transition-Table Generators (`verify_tla.sh --check`)

These five generators emit or `--check` TLA+ encodings derived directly from PE
table `.inc` definitions (separate from build-time Meson bridge codegen in
`scripts/codegen/`):

- `gen_pe_transition_table.py` — generates or checks the TLA translation of
  the production PE recorder transition table; `verify_tla.sh` rejects stale
  output before starting TLC.
- `gen_pe_commit_transition_table.py` — generates or checks the PE commit
  transition matrix consumed by `PeHotPathDietAndInlineBind.tla`.
- `gen_pe_stateblock_transition_table.py` — generates or checks the TLA
  translation of the production StateBlock serial/reference transition table;
  it also rejects enum events/actions/phases without a mapped row.
- `gen_pe_semantic_producer_table.py` — generates or checks the PE semantic
  producer transition table for TLC model alignment.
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
  hygiene (no CRLF/trailing whitespace, no tabs, `#pragma once`, no PE-side
  Apple/Metal includes, no cross-domain `*_internal.hpp` includes, no legacy
  `WMT` or non-`DXMT9_` env regressions; test `dxmt9-code-style-audit`).
- `audit_specs_hygiene.py` — checks `specs/` filename/frontmatter rules,
  relative Markdown links, `specs/index.md` topic coverage, and git-tracked
  `plan.md` exclusions (test `dxmt9-specs-hygiene-audit`, task `lint:specs`).
- `run_clang_tidy_diff.py` — runs `.clang-tidy` across changed or specified
  C/C++/ObjC++ files, routing Darwin sources to `build/` and Windows PE sources
  to `build-win32-x64-builtin/` (`mise run lint:tidy`).
- `audit_perf_docs_sources.py` — checks changed `docs/perfomance` leaves and
  current `accepted-verdict` leaves (including on a clean tree). It parses the
  supported semicolon/comma source syntax and simple `{a,b}` expansion, then
  requires every concrete source path to exist. Historical leaves remain
  outside the default scope; an explicitly marked `outdated:` leaf records
  that legacy evidence debt instead of silently making it current.
