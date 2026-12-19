#!/usr/bin/env python3
"""Audit formal/MANIFEST.toml integrity and @formal-binding anchors (R-VERIF-41.5)."""

from __future__ import annotations

from pathlib import Path
import re
import sys

from .manifest import DEFAULT_REPO_ROOT, lean_module_to_path, load_formal_manifest, load_tla_manifest


BINDING_RE = re.compile(r"@formal-binding:\s*(.+)$")
KV_RE = re.compile(r"([a-z_]+)=([^\s]+)")
SOURCE_EXTS = {".h", ".hpp", ".c", ".cpp", ".mm", ".m"}


def parse_binding_line(line: str) -> dict[str, str] | None:
    match = BINDING_RE.search(line)
    if not match:
        return None
    fields = dict(KV_RE.findall(match.group(1)))
    return fields


def scan_formal_bindings(repo_root: Path) -> list[tuple[str, int, dict[str, str]]]:
    found: list[tuple[str, int, dict[str, str]]] = []
    src_root = repo_root / "src"
    if not src_root.is_dir():
        return found
    for path in sorted(src_root.rglob("*")):
        if not path.is_file() or path.suffix not in SOURCE_EXTS:
            continue
        if "generated" in path.parts:
            continue
        rel = path.relative_to(repo_root).as_posix()
        text = path.read_text(encoding="utf-8", errors="replace")
        for idx, line in enumerate(text.splitlines(), start=1):
            parsed = parse_binding_line(line)
            if parsed is not None:
                found.append((rel, idx, parsed))
    return found


def audit(repo_root: Path = DEFAULT_REPO_ROOT) -> list[str]:
    errors: list[str] = []
    manifest = load_formal_manifest(repo_root)
    tla_manifest = load_tla_manifest(repo_root)
    lean_dir = manifest["meta"]["lean_dir"]
    tla_dir = repo_root / manifest["meta"]["tla_dir"]

    # 1. Generated headers & TLA generator entries exist (+ orphan checks per R-VERIF-41.5)
    registered_gen_headers: set[str] = set()
    for entry in manifest.get("generated_header", []):
        target = repo_root / entry["target"]
        registered_gen_headers.add(entry["target"])
        if not target.is_file():
            errors.append(f"missing generated header: {entry['target']}")
        mod_path = lean_module_to_path(repo_root, lean_dir, entry["lean_module"])
        if not mod_path.is_file():
            errors.append(f"generated header {entry['key']} references missing Lean module: {entry['lean_module']}")

    src_root = repo_root / "src"
    if src_root.is_dir():
        for gen_path in sorted(src_root.rglob("*.generated.hpp")):
            rel = gen_path.relative_to(repo_root).as_posix()
            if rel not in registered_gen_headers:
                errors.append(f"unregistered generated header on disk: {rel}")

    registered_lean_files: set[str] = set()
    for suite in manifest.get("lean_suite", []):
        for rel in suite.get("required_files", []):
            registered_lean_files.add(rel)
    lean_root = repo_root / lean_dir
    if lean_root.is_dir():
        for lean_path in sorted(lean_root.rglob("*.lean")):
            if ".lake" in lean_path.parts:
                continue
            rel = lean_path.relative_to(lean_root).as_posix()
            if rel not in registered_lean_files:
                errors.append(f"unregistered Lean file on disk: {lean_dir}/{rel}")

    for entry in manifest.get("tla_generated_table", []):
        if not (repo_root / entry["generator"]).is_file():
            errors.append(f"missing TLA generator script: {entry['generator']}")
        if not (repo_root / entry["target"]).is_file():
            errors.append(f"missing generated TLA table: {entry['target']}")
        for src_rel in entry.get("sources", []):
            if not (repo_root / src_rel).is_file():
                errors.append(f"TLA table {entry['target']} references missing source: {src_rel}")

    # 2. TLA domains & models exist
    tla_domains = {m["domain"] for m in tla_manifest.get("model", [])}
    tla_files = {
        p.relative_to(repo_root).as_posix()
        for p in tla_dir.rglob("*.tla")
    }

    # 3. Domain entries reference real specs, Lean modules, TLA domains, headers, and bound_sources
    domains: dict[str, dict] = {}
    declared_bound_sources: dict[str, str] = {}
    for dom in manifest.get("domain", []):
        name = dom["name"]
        if name in domains:
            errors.append(f"duplicate domain in formal/MANIFEST.toml: {name}")
            continue
        domains[name] = dom
        if not (repo_root / dom["spec"]).is_file():
            errors.append(f"domain '{name}': missing spec {dom['spec']}")
        for mod in dom.get("lean_modules", []):
            mod_path = lean_module_to_path(repo_root, lean_dir, mod)
            if not mod_path.is_file():
                errors.append(f"domain '{name}': missing Lean module {mod} ({mod_path.relative_to(repo_root)})")
        tdom = dom.get("tla_domain", "")
        if tdom and tdom not in tla_domains:
            errors.append(f"domain '{name}': unknown tla_domain '{tdom}'")
        for hdr in dom.get("generated_headers", []):
            if not (repo_root / hdr).is_file():
                errors.append(f"domain '{name}': missing generated header {hdr}")
        for src_rel in dom.get("bound_sources", []):
            src_path = repo_root / src_rel
            if not src_path.is_file():
                errors.append(f"domain '{name}': missing bound_source {src_rel}")
            declared_bound_sources[src_rel] = name

    # 4. Scan @formal-binding anchors across src/
    anchors = scan_formal_bindings(repo_root)
    seen_anchor_files: set[str] = set()
    for rel, lineno, fields in anchors:
        seen_anchor_files.add(rel)
        dom_name = fields.get("domain", "")
        if not dom_name:
            errors.append(f"{rel}:{lineno}: @formal-binding missing domain=<name>")
            continue
        if dom_name not in domains:
            errors.append(f"{rel}:{lineno}: @formal-binding references unknown domain '{dom_name}'")
        lean_mod = fields.get("lean")
        if lean_mod:
            mod_path = lean_module_to_path(repo_root, lean_dir, lean_mod)
            if not mod_path.is_file():
                errors.append(f"{rel}:{lineno}: @formal-binding references missing Lean module '{lean_mod}'")
        tla_ref = fields.get("tla")
        if tla_ref and tla_ref not in tla_files:
            errors.append(f"{rel}:{lineno}: @formal-binding references missing TLA model '{tla_ref}'")
        if not lean_mod and not tla_ref:
            errors.append(f"{rel}:{lineno}: @formal-binding must specify lean=<mod> and/or tla=<path>")
        if rel not in declared_bound_sources:
            errors.append(f"{rel}:{lineno}: @formal-binding file is not registered in formal/MANIFEST.toml bound_sources")

    for src_rel, dom_name in sorted(declared_bound_sources.items()):
        if src_rel not in seen_anchor_files:
            errors.append(f"domain '{dom_name}': bound_source {src_rel} lacks @formal-binding annotation")

    return errors


def main() -> int:
    errors = audit(DEFAULT_REPO_ROOT)
    if errors:
        for err in errors:
            print(f"formal binding audit: {err}", file=sys.stderr)
        return 1
    manifest = load_formal_manifest(DEFAULT_REPO_ROOT)
    anchors = scan_formal_bindings(DEFAULT_REPO_ROOT)
    print(
        f"formal binding audit ok: {len(manifest['domain'])} domains, "
        f"{len(manifest['generated_header'])} generated headers, "
        f"{len(manifest['tla_generated_table'])} TLA tables, "
        f"{len(anchors)} @formal-binding anchors"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
