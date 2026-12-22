#!/usr/bin/env python3
"""Audit formal/MANIFEST.toml integrity and @formal-binding anchors (R-VERIF-41.5)."""

from __future__ import annotations

from pathlib import Path
import re
import sys

from .manifest import DEFAULT_REPO_ROOT, lean_module_to_path, load_formal_manifest, load_tla_manifest


BINDING_RE = re.compile(r"@formal-binding:\s*(.+)$")
KV_RE = re.compile(r"([a-z_]+)=([^\s]+)")
F_OBLIGATION_DEF_RE = re.compile(r"^\s*-\s+\*\*(F-[A-Z0-9]+-[0-9]+\.[0-9]+)\b")
INCLUDE_RE = re.compile(r'#include\s+"([^"]+)"')
SOURCE_EXTS = {".h", ".hpp", ".c", ".cpp", ".mm", ".m"}


def scan_spec_formal_obligations(repo_root: Path) -> dict[str, tuple[str, str]]:
    """Collect every F-<DOMAIN>-<N>.<M> obligation declared in specs/**/requirements.md.

    Returns mapping: obligation_id -> (relative_spec_path, "active" | "planned").
    """
    obligations: dict[str, tuple[str, str]] = {}
    specs_root = repo_root / "specs"
    if not specs_root.is_dir():
        return obligations
    for path in sorted(specs_root.rglob("requirements.md")):
        rel = path.relative_to(repo_root).as_posix()
        # specs/verification/requirements.md is a cross-domain index, not an owner.
        if rel == "specs/verification/requirements.md":
            continue
        section_planned = False
        for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            if line.startswith("#"):
                lower = line.lower()
                section_planned = "planned" in lower and "implemented" not in lower
                continue
            match = F_OBLIGATION_DEF_RE.match(line)
            if match:
                fid = match.group(1)
                obligations[fid] = (rel, "planned" if section_planned else "active")
    return obligations


def scan_included_header_basenames(repo_root: Path) -> set[str]:
    included: set[str] = set()
    src_root = repo_root / "src"
    if not src_root.is_dir():
        return included
    for path in src_root.rglob("*"):
        if not path.is_file() or path.suffix not in SOURCE_EXTS:
            continue
        if "generated" in path.parts:
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        for match in INCLUDE_RE.finditer(text):
            included.add(Path(match.group(1)).name)
    return included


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

    registered_gen_incs: set[str] = set()
    for entry in manifest.get("tla_generated_table", []):
        if not (repo_root / entry["generator"]).is_file():
            errors.append(f"missing TLA generator script: {entry['generator']}")
        if not (repo_root / entry["target"]).is_file():
            errors.append(f"missing generated TLA table: {entry['target']}")
        cpp_target = entry.get("cpp_target", "")
        if cpp_target:
            registered_gen_incs.add(cpp_target)
            if not (repo_root / cpp_target).is_file():
                errors.append(f"missing generated C++ table: {cpp_target}")
        for src_rel in entry.get("sources", []):
            if not (repo_root / src_rel).is_file():
                errors.append(f"TLA table {entry['target']} references missing source: {src_rel}")

    for entry in manifest.get("api_constants_generated", []):
        if not (repo_root / entry["spec"]).is_file():
            errors.append(f"missing API constants spec: {entry['spec']}")
        if not (repo_root / entry["generator"]).is_file():
            errors.append(f"missing API constants generator: {entry['generator']}")
        target_rel = entry["target"]
        if not (repo_root / target_rel).is_file():
            errors.append(f"missing generated API constants output: {target_rel}")
        if target_rel.endswith(".generated.inc"):
            registered_gen_incs.add(target_rel)

    if src_root.is_dir():
        for gen_inc in sorted(src_root.rglob("*.generated.inc")):
            rel = gen_inc.relative_to(repo_root).as_posix()
            if rel not in registered_gen_incs:
                errors.append(f"unregistered generated .inc on disk: {rel}")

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

    # 5. Every domain must have >=1 @formal-binding anchor, and every generated header must be included in src/.
    for name, dom in sorted(domains.items()):
        if not dom.get("bound_sources"):
            errors.append(
                f"domain '{name}': bound_sources is empty (every active formal domain requires >=1 @formal-binding source)"
            )

    included_basenames = scan_included_header_basenames(repo_root)
    for entry in manifest.get("generated_header", []):
        hdr_name = Path(entry["target"]).name
        if hdr_name not in included_basenames:
            errors.append(
                f"generated header {entry['target']} is not #include'd by any non-generated file in src/"
            )
    for cpp_rel in sorted(registered_gen_incs):
        inc_name = Path(cpp_rel).name
        if inc_name not in included_basenames:
            errors.append(
                f"generated C++ table {cpp_rel} is not #include'd by any non-generated file in src/"
            )

    # 5b. Every exported inline constexpr function in every generated header must have
    # >= 1 call site in non-generated src/ (or be delegated to by another helper inside
    # the same header) so Lean-reflected SSOT predicates never rot as dead symbols.
    if src_root.is_dir():
        non_gen_src_chunks: list[str] = []
        for path in sorted(src_root.rglob("*")):
            if (
                path.is_file()
                and path.suffix in {".hpp", ".h", ".cpp", ".mm", ".c"}
                and "/generated/" not in path.as_posix()
            ):
                non_gen_src_chunks.append(path.read_text(encoding="utf-8", errors="ignore"))
        non_gen_src_corpus = "\n".join(non_gen_src_chunks)
        fn_decl_re = re.compile(r"inline\s+constexpr\s+[^\(\n]+?\b([A-Za-z_][A-Za-z0-9_]*)\s*\(")
        for entry in manifest.get("generated_header", []):
            hdr_path = repo_root / entry["target"]
            if not hdr_path.is_file():
                continue
            hdr_text = hdr_path.read_text(encoding="utf-8", errors="ignore")
            for fn_name in fn_decl_re.findall(hdr_text):
                call_pat = re.compile(rf"\b{re.escape(fn_name)}\s*(?:<[^>\n]+>)?\s*\(")
                in_src = bool(call_pat.search(non_gen_src_corpus))
                in_hdr_helper = len(call_pat.findall(hdr_text)) > 1
                if not in_src and not in_hdr_helper:
                    errors.append(
                        f"generated function {entry['target']}::{fn_name} has 0 callers in src/"
                    )

    # 5c. Audit `// @lean-extracted: <LeanConst>` kernel-extracted functions in generated headers.
    lean_extract_re = re.compile(r"^//\s*@lean-extracted:\s*([A-Za-z0-9_.]+)\s*$", re.MULTILINE)
    lean_sem_dir = repo_root / lean_dir / "Dxmt9Semantics"
    lean_def_corpus = ""
    if lean_sem_dir.is_dir():
        lean_def_corpus = "\n".join(
            p.read_text(encoding="utf-8", errors="ignore")
            for p in sorted(lean_sem_dir.glob("*.lean"))
        )
    lean_extracted_count = 0
    for entry in manifest.get("generated_header", []):
        hdr_path = repo_root / entry["target"]
        if not hdr_path.is_file():
            continue
        hdr_text = hdr_path.read_text(encoding="utf-8", errors="ignore")
        for full_name in lean_extract_re.findall(hdr_text):
            lean_extracted_count += 1
            short_name = full_name.rsplit(".", 1)[-1]
            if not re.search(rf"^\s*(?:private\s+)?def\s+{re.escape(short_name)}\b", lean_def_corpus, re.MULTILINE):
                errors.append(
                    f"generated header {entry['target']} cites @lean-extracted '{full_name}' "
                    f"whose def '{short_name}' was not found in formal/lean/Dxmt9Semantics/"
                )
    if lean_extracted_count == 0:
        errors.append("no @lean-extracted kernel-compiled functions found across generated headers")

    # 6. 2-Tier F-<DOMAIN>-<N>.<M> obligation enforcement (active -> manifest+binding; planned -> domain gap.md).
    spec_obligations = scan_spec_formal_obligations(repo_root)
    manifest_f_reqs: set[str] = set()
    for entry in manifest.get("generated_header", []):
        for req in entry.get("requirements", []):
            if req.startswith("F-"):
                manifest_f_reqs.add(req)
    for dom in manifest.get("domain", []):
        for req in dom.get("requirements", []):
            if req.startswith("F-"):
                manifest_f_reqs.add(req)

    for fid, (spec_rel, tier) in sorted(spec_obligations.items()):
        if tier == "active":
            if fid not in manifest_f_reqs:
                errors.append(
                    f"active formal obligation {fid} ({spec_rel}) is not registered in formal/MANIFEST.toml"
                )
        else:
            gap_path = (repo_root / spec_rel).parent / "gap.md"
            gap_text = gap_path.read_text(encoding="utf-8", errors="replace") if gap_path.is_file() else ""
            if fid not in gap_text:
                errors.append(
                    f"planned formal obligation {fid} ({spec_rel}) is not tracked in {gap_path.relative_to(repo_root)}"
                )

    for fid in sorted(manifest_f_reqs - set(spec_obligations)):
        errors.append(
            f"formal/MANIFEST.toml references unknown formal obligation {fid} not defined in specs/**/requirements.md"
        )

    return errors


def main() -> int:
    errors = audit(DEFAULT_REPO_ROOT)
    if errors:
        for err in errors:
            print(f"formal binding audit: {err}", file=sys.stderr)
        return 1
    manifest = load_formal_manifest(DEFAULT_REPO_ROOT)
    anchors = scan_formal_bindings(DEFAULT_REPO_ROOT)
    lean_extract_re = re.compile(r"^//\s*@lean-extracted:\s*([A-Za-z0-9_.]+)\s*$", re.MULTILINE)
    extracted_total = 0
    for entry in manifest.get("generated_header", []):
        hdr_path = DEFAULT_REPO_ROOT / entry["target"]
        if hdr_path.is_file():
            extracted_total += len(lean_extract_re.findall(hdr_path.read_text(encoding="utf-8", errors="ignore")))
    print(
        f"formal binding audit ok: {len(manifest['domain'])} domains, "
        f"{len(manifest['generated_header'])} generated headers, "
        f"{len(manifest['tla_generated_table'])} TLA tables, "
        f"{len(manifest.get('api_constants_generated', []))} API constant outputs, "
        f"{len(anchors)} @formal-binding anchors, "
        f"{extracted_total} @lean-extracted functions"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
