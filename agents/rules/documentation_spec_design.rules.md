---
description: Technical spec and requirements authoring rules — arc42, C4 views, Trade-offs/Pros & Cons, DXMT/DOD, Wine conformance, verification, and benchmarks
paths:
  - "specs/**/spec.md"
  - "specs/**/requirements.md"
globs: "specs/**/{spec,requirements}.md"
alwaysApply: false
---

# Spec & Requirements Authoring (`requirements.md` / `spec.md`)

Read the [spec authoring router](documentation_spec.rules.md) alongside this rule.

`requirements.md` defines **what** must hold (normative functional contracts with `R-*` IDs, domain-owned formal proof obligations with `F-<DOMAIN>-*` IDs per `R-VERIF-41.1`, compatibility scope, and acceptance obligations). `spec.md` explains **how** the chosen design satisfies those requirements (ownership, boundaries, runtime ordering, failure policy, and verification mapping).

## Architecture Documentation (`arc42` + `C4`)

For new topics and substantive spec revisions (existing topics do not require bulk heading migration), organize `spec.md` using a tailored [arc42](https://arc42.org/overview/) and [C4](https://c4model.com/diagrams) structure:

| arc42 Concern | Canonical Home |
|---|---|
| Goals, compatibility scope, constraints, requirement & formal IDs | `requirements.md` (`R-*`, `F-<DOMAIN>-*`) |
| Context, solution strategy, building blocks, runtime behavior, deployment, crosscutting concepts | `spec.md` |
| Durable architectural decisions & supersession rationale | Accepted design in `spec.md`; decision rationale in `log.md` |
| Risks & open mismatches | Design trade-offs in `spec.md`; verified open gaps in `gap.md` |

Recommended `spec.md` outline (keep `Overview` and `Verification` stable; combine or omit sections that add no signal):

| Section | Focus |
|---|---|
| `Overview` | Dominant approach, links to `requirements.md`, `log.md`, and `gap.md` |
| `Context & Boundaries` | PE/unix/Metal boundary, external consumers (`Wine`, `macdrv`, `Metal`), owned contracts |
| `Constraints & Solution Strategy` | Key design choices responding to `R-*` and DOD constraints |
| `Building Blocks` | Module responsibilities, C4 component diagram when clarifying ownership, `path + symbol` links |
| `Runtime Behavior` | Dynamic Mermaid diagrams (`sequenceDiagram`, `stateDiagram-v2`, `flowchart TD`) for ordering, concurrency, reset/lost-device, and failure policy |
| `Verification` | Concrete mapping from `R-*` and `F-<DOMAIN>-*` to domain formal contracts (`R-VERIF-41.1`: `formal/` models, `src/*/generated/` anchors, explicit exclusions), Meson native specs, `tests/verification/`, `shader_runner_dxmt9`, or Wine conformance targets |
| `Trade-offs / Pros & Cons` | Optional comparison when one design beat plausible alternatives |

- Cite code with **file `path` + symbol name**, never `path:LINE` (see [documentation.rules.md](documentation.rules.md#citing-code-from-specs-and-docs)).
- Do not add diagrams that merely restate a directory tree; pair structural views with dynamic runtime ordering diagrams for concurrent or stateful paths.

## Trade-offs / Pros & Cons (Optional)

Include this section when a design selects one approach over realistic alternatives and the reasoning would otherwise be lost; skip when obvious. `spec.md` holds only the **currently accepted design** — link `log.md` for superseded decision history.

```markdown
#### Approach: <chosen mechanism>

- **Pros:** concise benefit 1; benefit 2
- **Cons:** cost or coupling accepted
- **Considered alternatives:** alternative A (rejected because ...); alternative B
- **Why this won:** one-sentence deciding factor
```

Promote/demote outcomes cleanly:
- Meets [ADR threshold](documentation_spec_decisions.rules.md#decision-threshold) → append one `log.md` entry and link it.
- Becomes a project-wide recurring rule → extract concise rule into `agents/rules/` and link `log.md`.
- Deep comparative study → move evidence to `researches/{target}.researches.md` with a `Why` link back here.
- Still undecided → add a `Q-*` entry in `Open Questions` and mark `TBD(Q-...)`.

## DXMT / DOD Rules

Specs touching hot paths **MUST** preserve the DXMT-shaped PE/unix/Metal split:

| Owner | Must Own |
|---|---|
| PE D3D9 layer | COM validation, Windows-visible state, getters, state blocks |
| `CommandRecorder` / `CommandChunk` | POD packet construction and retained handle derivation |
| `winemetal` bridge | ABI marshalling only |
| Unix importer | Packet validation, canonicalization, handle lookup, retention |
| `CommandQueue` | Ordered replay, encode/finish threads, sequence IDs, frame tokens |
| `Presenter` | Drawable acquisition and present encoding |

- Hot-path `Set*`, `Draw*`, and ordinary `Clear` calls record into chunks/shared rings; never regress to one PE/unix call per operation.
- Wire records **MUST** be POD, versioned, bounds-checked, and free of COM, ObjC, unix-object pointers, lambdas, or process-local containers.
- Express state, draw, shader, descriptor, barrier, and retention logic as stateless value transforms where possible.
- Runtime probes prove GPU-visible behavior; they do not replace stateless transform assertions or deterministic queue/bridge checks.
- Document any intentional divergence from upstream DXMT as an ABI, ownership, or Wine-boundary reason.

## Wine Conformance

Wine D3D9 tests are behavioral oracles, not an implementation structure requirement:

- Cite the Wine source file and test function when practical and state Windows parity vs. Wine runtime/deployment scope.
- Keep Wine conformance manifests separate from native unit tests; keep Wine conformance provenance explicit under dxmt9's LGPL-2.1-or-later policy.
- Preserve license and provenance notes on external fixtures or corpus inputs.

## Tests & Verification

Use the [test selection matrix](../../specs/tests/spec.md#evidence-selection)
and [testing rule](test.rules.md). Bind each changed requirement to the
production boundary, fixture or input domain, runnable target, observable
assertion and exclusions. For generated cases include coverage and replay.

| Evidence | Use For |
|---|---|
| Native Meson unit tests | Stateless transforms, packet schemas, descriptors, HRESULT helpers |
| Native property tests and optional seeded fuzzing | Invariants, differential traces, rejection paths, reduced counterexamples |
| Temporal models and controlled schedules | Safety, conditional progress, negative controls and model-to-code correspondence |
| Cost-guided search | Reproducible work amplification candidates for separate timing |
| `shader_runner_dxmt9` | GPU-visible shader, texture, geometry, and render-state readback |
| Wine PE conformance (`MANIFEST.toml`) | Public D3D9 ABI, COM, HRESULT, loader, and window behavior |
| TLA+ / runtime assertions | Queue, resource lifetime, encoder lifecycle, query sequence safety |
| Benchmarks (`dxmt9-bench`) | Bridge-op budget, batching, throughput, frame timing |

- Prefer deterministic unit or fake-backend evidence before sleep/timing-sensitive runtime evidence.
- Each owning domain spec owns its domain formal verification contract (`R-VERIF-41.1`, [formal.rules.md](formal.rules.md), [verification.rules.md](verification.rules.md)): proof obligations, `formal/` model mapping, `src/*/generated/` table anchors, and explicit exclusions. Do not add new domain formal chapters under `specs/verification/`.
- Stateful rendering optimizations **MUST** classify their layers against `specs/verification/requirements.md` `R-VERIF-1.5`–`1.8` (semantic, bounded refinement, model/code binding, GPU oracle, wild, perf); put missing layers in `specs/<topic>/gap.md` instead of treating a wild run as proof.

## Benchmarks

Benchmark specs **MUST** define regression thresholds and measure logical D3D9 op count, bridge op count by class, chunk commit count, compatibility fallback count, and frame timing/throughput. A rendering-correct path fails DXMT merge readiness if it regresses to per-state or per-draw bridge calls.
