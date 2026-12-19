---
description: dxmt9 spec authoring router and shared contracts for layout, requirement IDs, RFC 2119 language, open questions, and research notes
paths:
  - "specs/**/*.md"
globs: "specs/**/*.md"
alwaysApply: false
---

# dxmt9 Spec Authoring

Specs describe durable behavior, architecture, compatibility contracts, verified open gaps, and accepted architectural decisions (`specs/**/*.md`). They are not work logs, delivery checklists, or release diaries. Implementation sequencing belongs in gitignored `plan.md` files or scratchpads.

## Read by Artifact

Apply this shared contract to every spec file, and read the artifact-specific rule for the file you edit:

| Artifact / Task | Rule | Owns |
|---|---|---|
| Requirements & design (`requirements.md`, `spec.md`) | [documentation_spec_design.rules.md](documentation_spec_design.rules.md) | arc42 + C4 structure, Trade-offs/Pros & Cons, DXMT/DOD, Wine oracle, verification, benchmarks |
| Open gaps (`gap.md`, `gap_*.md`) | [documentation_spec_gap.rules.md](documentation_spec_gap.rules.md) | Active spec-vs-implementation divergence, evidence, resolution conditions |
| Decision log (`log.md`) | [documentation_spec_decisions.rules.md](documentation_spec_decisions.rules.md) | ADR threshold, append-only `## [YYYY-MM-DD] decision \| ...` entries, `Supersedes` |
| Execution plans (`plan.md`, `*.plan.md`) | [documentation_spec_planning.rules.md](documentation_spec_planning.rules.md) | Local-only task DAG, file-conflict matrix, per-batch verification gates |

## Spec Layout

Root `specs/` is organized by domain/topic:

| Topic | Role |
|---|---|
| `specs/architecture/` | Project-wide architecture, DOD, provenance, ARM64/ARM64EC readiness, module layout |
| `specs/configuration/` | Runtime configuration (`dxmt9.conf`, `DXMT9_CONFIG`, profiles, cold POD snapshot, log/cache) |
| `specs/d3d9/` (+ `{caps,formats,queries,recorder,shader,wsi}/`) | D3D9 COM/API behavior, state, resources, queries, shaders (`ir-air`, `batch-gate`, `unified-ir`), WSI |
| `specs/backend/` (+ `{direct-wire-encode,pass-lowering,metal4,memory-lifetime,surface-ops,lock-scope}/`) | Metal 4 DirectWireEncode, Shared-Ring, pass lowering, UMA lifetime, surface ops, lock scope |
| `specs/tracing/` (+ `{collection,clocks,external-probes,artifact-retention}/`) | Engine-integrated Perfetto, GPU/PE clocks, REA probes, retention, diagnostic consumers |
| `specs/winemetal/` | Wine PE / unixlib bridge contracts and cross-process surface compatibility |
| `specs/deploy/` | Wine runtime and app-local / release packaging |
| `specs/tests/` | Risk-based test selection, unit and property checks, fuzz coverage and replay, shader corpus and Wine conformance |
| `specs/verification/` | Verification **meta-specs only** (`R-VERIF-41.1`): methodology, evidence ladder, `formal/` & manifest schemas, `generator` ↔ `generated` contracts, formal-binding convention, fuzz/hunt/AGX provenance, thin orchestration, CI strictness (domain formal contracts belong in `specs/<domain>/`; executable Lean/TLA+ models move to `formal/`, currently staged under `specs/verification/{lean,tla}`) |
| `specs/benchmarks/` | Performance workloads, seed graduation, timing eligibility, baselines, regression policy and counter schema |
| `specs/experiments/` (+ `{harness,runtime}/`) | Wild integration experiments, harness stages, Wine runtime lifecycle |
| `specs/d3d7/`, `specs/d3d8/` | Compatibility shim layers |
| `specs/<topic>/gap.md` | Topic-owned open implementation/evidence gap tracker |
| `specs/<topic>/log.md` | Topic-owned append-only ADR decision log |
| `specs/gap.md` | Root gap index and cross-topic rollup |

Standard filenames inside a topic are `requirements.md`, `spec.md`, `gap.md`, and `log.md` (plus root `specs/README.md`, `specs/index.md`, and committed coverage inventories `specs/d3d9/gap_d3d9.md`, `specs/tests/gap_d3d9_wine_test.md`). Do not add sidecar `*.md` files outside these standard names or `researches/{target}.researches.md`.

Durable `specs/**/*.md` documents (excluding `specs/README.md`, `plan.md`, and `*.plan.md`) **MUST** carry YAML frontmatter with exact keys `type`, `title`, `description`, and `tags` (`type` in `Spec`, `Spec Requirements`, `Spec Gap`, `Spec Log`, `Spec Index`, `Spec Gap Index`). `scripts/check/audit_specs_hygiene.py` (`dxmt9-specs-hygiene-audit`) enforces filenames, frontmatter, relative Markdown links, `specs/index.md` coverage, untracked plans, `log.md` ADR format, and `gap.md` hygiene warnings.

## Requirement IDs

| Area | Prefix |
|---|---|
| Whole-project architecture | `R-ARCH-*` |
| Runtime configuration | `R-CFG-*` |
| D3D9 frontend layer | `R-CORE-*` |
| D3D9 caps / formats | `R-CAPS-*`, `R-FORMAT-*` |
| Metal backend | `R-BACK-*` |
| Wine / Metal bridge | `R-WMB-*` |
| Tests and conformance | `R-TEST-*` |
| Deployment | `R-DEPLOY-*` |
| Verification meta / legacy relocated | `R-VERIF-*` |
| Domain-owned formal obligations (`R-VERIF-41.1`) | `F-<DOMAIN>-*` (`F-CORE-*`, `F-QUERY-*`, `F-CAPS-*`, `F-SHADER-*`, `F-REC-*`, `F-BACK-*`, `F-WSI-*`, `F-CFG-*`, `F-TRACE-*`) |
| Benchmarks | `R-BENCH-*` |
| Experiments / harness / runtime | `R-WILD-*`, `R-HARN-*`, `R-RT-*` |
| D3D7 / D3D8 shims | `R-D3D7-*`, `R-D3D8-*` |

- State one observable contract per ID and state the compatibility scope (Windows D3D9 behavior, Wine runtime compatibility, DXMT-shaped architecture, or DOD transform design).
- Keep functional requirements (`R-*`), verification meta/legacy rules (`R-VERIF-*`), and new domain-owned formal proof obligations (`F-<DOMAIN>-<N>.<M>`) strictly separate: every `F-*` obligation MUST live in its owning `specs/<domain>/`, trace to the functional `R-*` requirement(s) it proves, declare its proof/reflection artifact (`Lean 4`, `TLA+`, `generated/` header, or differential oracle), and fix explicit exclusions. Never renumber relocated legacy `R-VERIF-2`–`40` IDs.
- Keep IDs stable. When retiring an obsolete requirement ID, never reuse its number: prefix its body with `*(Retired <date>. ID retained, not reused.)*`, keep a tombstone summarizing what it used to require and what replaces it, and record a `log.md` ADR entry if the retirement meets the decision threshold.
- Update cross-references in `spec.md`, tests, benchmarks, verification docs, and `gap.md` when contracts change.

## Normative Language (RFC 2119)

- Uppercase `MUST`, `MUST NOT`, `SHOULD`, `SHOULD NOT`, and `MAY` are normative assertions and belong in `requirements.md` and `spec.md`.
- Avoid vague criteria ("works correctly", "optimize", "support later") and avoid `shall` or lowercase `must`/`should`/`may` for normative requirements.
- `gap.md`, `log.md`, and research notes **MUST NOT** introduce new normative requirements (`log.md` may quote the resulting contract from `requirements.md`/`spec.md`).

## Open Questions & TBD Markers

Unresolved product or architecture choices belong in an `## Open Questions` section in `requirements.md` or `spec.md` with stable `Q-*` IDs (`Q-CORE-*`, `Q-BACK-*`, `Q-WMB-*`, etc.):

- Each entry carries options (optional), blocked IDs/sections, and a required `Resolve when:` trigger (never an assignee or date). Omit the section when empty.
- Mark undecided inline contracts `TBD(Q-...)`; avoid bare `TBD` without a `Q-*` reference.
- When resolved: update `requirements.md`/`spec.md`, remove all `TBD(Q-...)` markers and the `Q-*` entry (never reuse the ID), and add a `log.md` ADR citing `Resolves Q-...` if the choice meets the decision threshold.

## Research Notes

Use `specs/<topic>/researches/{target}.researches.md` only for substantial comparative investigations (DXMT/DXVK/D9VK/Wine/D3D9On12 behavior, license/provenance analysis, Metal hardware behavior). Every research note needs **Subject**, **Why** (link to the consuming spec section — delete orphaned research notes with no consumer), **Findings**, and **Implications**. Once a finding becomes a constraint, move the rule into `requirements.md`/`spec.md` and link the note.

## Workflow

1. Update `requirements.md` when behavior or compatibility scope changes.
2. Update `spec.md` when ownership, data layout, ABI, ordering, or failure behavior changes.
3. Update `specs/<topic>/gap.md` for verified partial or missing work/evidence.
4. Append a `specs/<topic>/log.md` entry only if an accepted choice meets the [decision threshold](documentation_spec_decisions.rules.md#decision-threshold).
5. Run `bash scripts/run_python.sh scripts/check/audit_specs_hygiene.py --strict-gaps` and `git diff --check`.

## Compatibility Anchors

### log.md
See [documentation_spec_decisions.rules.md](documentation_spec_decisions.rules.md).

### Decision Threshold
See [documentation_spec_decisions.rules.md#decision-threshold](documentation_spec_decisions.rules.md#decision-threshold).

### Gap Tracking
See [documentation_spec_gap.rules.md](documentation_spec_gap.rules.md).

### Implementation Plans
See [documentation_spec_planning.rules.md](documentation_spec_planning.rules.md).
