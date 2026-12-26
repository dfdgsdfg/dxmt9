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
- `verify_tla.sh` checks safety, progress and expected counterexamples for
  DirectWireEncode, PE, queue, resource, lock, encoder, WSI, query and tracing
  protocols (`meson test -C build --suite tla`; inventory/tables only: `dxmt9-verify-tla-inventory`). The [active TLC inventory](../../specs/verification/spec.md#exact-active-tlc-inventory)
  lists the models and configuration counts. The five TLA+
  transition-table generators (`gen_pe_*.py`) invoked by `verify_tla.sh` live
  under [`scripts/codegen/`](../codegen/README.md).
- `verify_tlaps.sh` runs TLAPS unbounded inductive proofs (`*_Proofs.tla`) via
  `formal/prove.py --tlaps` (`dxmt9-verify-tlaps`; inventory only:
  `dxmt9-verify-tlaps-inventory`).
- `audit_perf_counter_table.py` — text-based audit detecting fields added to
  the `Counters` struct that are never referenced from `kCounterTable`,
  preventing silent-miss regressions in `[dxmt9-perf]` output (test
  `dxmt9-perf-counter-table-audit`).
- `audit_code_style.py` — checks baseline C/C++/ObjC++ style and boundary
  hygiene (no CRLF/trailing whitespace, no tabs, `#pragma once`, no PE-side
  Apple/Metal includes, no cross-domain `*_internal.hpp` includes, no legacy
  `WMT` or non-`DXMT9_` env regressions; test `dxmt9-code-style-audit`).
- `audit_specs_hygiene.py` — checks `specs/` filename/frontmatter rules,
  relative Markdown links, `specs/index.md` topic coverage, git-tracked
  `plan.md` exclusions, `log.md` ADR grammar/order, and `gap.md` row-length /
  closed-row warnings (`--strict-gaps`; test `dxmt9-specs-hygiene-audit`, task
  `lint:specs`).
- `run_clang_tidy_diff.py` — runs `.clang-tidy` across changed or specified
  C/C++/ObjC++ files, routing Darwin sources to `build/` and Windows PE sources
  to `build-win32-x64-builtin/` (`mise run lint:tidy`).
- `audit_perf_docs_sources.py` — checks changed `docs/performance` leaves and
  current `accepted-verdict` leaves (including on a clean tree). It parses the
  supported semicolon/comma source syntax and simple `{a,b}` expansion, then
  requires every concrete source path to exist. Historical leaves remain
  outside the default scope; an explicitly marked `outdated:` leaf records
  that legacy evidence debt instead of silently making it current.
