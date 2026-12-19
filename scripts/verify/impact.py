#!/usr/bin/env python3
"""Map changed repository files to impacted formal domains and checks (R-VERIF-41.6)."""

from __future__ import annotations

from pathlib import Path
import subprocess

from .binding_audit import scan_formal_bindings
from .manifest import DEFAULT_REPO_ROOT, load_formal_manifest


def git_changed_files(repo_root: Path = DEFAULT_REPO_ROOT) -> list[str]:
    out: set[str] = set()
    for cmd in (
        ["git", "diff", "--name-only", "HEAD"],
        ["git", "ls-files", "--others", "--exclude-standard"],
    ):
        res = subprocess.run(cmd, cwd=repo_root, capture_output=True, text=True)
        if res.returncode == 0:
            for line in res.stdout.splitlines():
                line = line.strip()
                if line:
                    out.add(line)
    return sorted(out)


def compute_impact(changed_files: list[str], repo_root: Path = DEFAULT_REPO_ROOT) -> dict:
    manifest = load_formal_manifest(repo_root)
    anchor_domains: dict[str, set[str]] = {}
    for rel, _, fields in scan_formal_bindings(repo_root):
        if "domain" in fields:
            anchor_domains.setdefault(rel, set()).add(fields["domain"])

    impacted_domains: set[str] = set()
    lean_suites: set[str] = set()
    tla_domains: set[str] = set()
    tests: set[str] = set()
    gpu_oracles: set[str] = set()
    need_generate_lean = False
    need_generate_tla = False

    gen_hdr_domain = {h["target"]: h["domain"] for h in manifest.get("generated_header", [])}
    tla_gen_targets: set[str] = set()
    tla_source_domains: dict[str, set[str]] = {}
    for entry in manifest.get("tla_generated_table", []):
        tla_gen_targets.add(entry["target"])
        tla_gen_targets.add(entry["generator"])
        dom = entry.get("domain", "")
        for src_path in entry.get("sources", []):
            tla_gen_targets.add(src_path)
            if dom:
                tla_source_domains.setdefault(src_path, set()).add(dom)
        if dom:
            tla_source_domains.setdefault(entry["target"], set()).add(dom)
            tla_source_domains.setdefault(entry["generator"], set()).add(dom)

    for path in changed_files:
        if path in anchor_domains:
            impacted_domains.update(anchor_domains[path])
        if path in gen_hdr_domain:
            impacted_domains.add(gen_hdr_domain[path])
            need_generate_lean = True
        if path in tla_gen_targets or path.endswith(".inc"):
            need_generate_tla = True
            if path in tla_source_domains:
                impacted_domains.update(tla_source_domains[path])
        if path.startswith("formal/lean/"):
            need_generate_lean = True
            if "Dxmt9Rings" in path:
                lean_suites.add("rings")
            if any(k in path for k in ("Dxmt9State", "Dxmt9Pass", "Dxmt9Lifetime", "Dxmt9Query", "Dxmt9Wire", "Dxmt9ShaderPolicy", "Dxmt9Reduction", "Dxmt9Formal")):
                lean_suites.add("formal")
            if "Dxmt9Semantics" in path:
                lean_suites.add("semantics")
        if path.startswith("formal/tla/"):
            parts = path.split("/")
            if len(parts) >= 4 and parts[2] != "generated":
                tla_domains.add(parts[2])
        for dom in manifest.get("domain", []):
            if path in dom.get("bound_sources", []) or path == dom["spec"]:
                impacted_domains.add(dom["name"])
            for mod in dom.get("lean_modules", []):
                mod_file = f"formal/lean/{mod.replace('.', '/')}.lean"
                if path == mod_file:
                    impacted_domains.add(dom["name"])

    for dom in manifest.get("domain", []):
        if dom["name"] not in impacted_domains:
            continue
        if dom.get("tla_domain"):
            tla_domains.add(dom["tla_domain"])
        tests.update(dom.get("verification_tests", []))
        gpu_oracles.update(dom.get("gpu_oracles", []))
        for mod in dom.get("lean_modules", []):
            if mod.startswith("Dxmt9Rings"):
                lean_suites.add("rings")
            elif mod.startswith("Dxmt9Semantics"):
                lean_suites.add("semantics")
            else:
                lean_suites.add("formal")

    return {
        "changed_files": changed_files,
        "impacted_domains": sorted(impacted_domains),
        "lean_suites": sorted(lean_suites),
        "tla_domains": sorted(tla_domains),
        "need_generate_lean": need_generate_lean,
        "need_generate_tla": need_generate_tla,
        "verification_tests": sorted(tests),
        "gpu_oracles": sorted(gpu_oracles),
    }
