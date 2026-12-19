#!/usr/bin/env python3
"""Render the formal traceability matrix across domains (R-VERIF-41.6)."""

from __future__ import annotations

from pathlib import Path

from .manifest import DEFAULT_REPO_ROOT, load_formal_manifest, load_tla_manifest


def build_matrix(repo_root: Path = DEFAULT_REPO_ROOT) -> list[dict]:
    manifest = load_formal_manifest(repo_root)
    tla_manifest = load_tla_manifest(repo_root)

    tla_counts: dict[str, int] = {}
    for m in tla_manifest.get("model", []):
        tla_counts[m["domain"]] = tla_counts.get(m["domain"], 0) + 1

    rows: list[dict] = []
    for dom in manifest.get("domain", []):
        tdom = dom.get("tla_domain", "")
        rows.append(
            {
                "domain": dom["name"],
                "spec": dom["spec"],
                "requirements": dom.get("requirements", []),
                "lean_count": len(dom.get("lean_modules", [])),
                "tla_domain": tdom,
                "tla_models": tla_counts.get(tdom, 0) if tdom else 0,
                "generated_headers": len(dom.get("generated_headers", [])),
                "bound_sources": len(dom.get("bound_sources", [])),
                "verification_tests": dom.get("verification_tests", []),
                "gpu_oracles": dom.get("gpu_oracles", []),
                "exclusions": dom.get("exclusions", []),
            }
        )
    return rows


def render_markdown(rows: list[dict]) -> str:
    lines = [
        "| Domain | Lean | TLA+ | Generated | Bound | Verification Tests | GPU Oracles |",
        "|---|---:|---:|---:|---:|---|---|",
    ]
    for r in rows:
        tla_label = f"{r['tla_domain']} ({r['tla_models']})" if r["tla_domain"] else "—"
        vtests = ", ".join(f"`{t}`" for t in r["verification_tests"]) or "—"
        goracles = ", ".join(f"`{t}`" for t in r["gpu_oracles"]) or "—"
        lines.append(
            f"| `{r['domain']}` | {r['lean_count']} | {tla_label} | {r['generated_headers']} "
            f"| {r['bound_sources']} | {vtests} | {goracles} |"
        )
    return "\n".join(lines)
