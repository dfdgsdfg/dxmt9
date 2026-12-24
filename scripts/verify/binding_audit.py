#!/usr/bin/env python3
"""Audit formal/MANIFEST.toml integrity and @formal-binding anchors (R-VERIF-41.5)."""

from __future__ import annotations

from pathlib import Path
import json
import re
import sys

from .manifest import DEFAULT_REPO_ROOT, lean_module_to_path, load_formal_manifest, load_tla_manifest


BINDING_RE = re.compile(r"@formal-binding:\s*(.+)$")
KV_RE = re.compile(r"([a-z_]+)=([^\s]+)")
F_OBLIGATION_DEF_RE = re.compile(r"^\s*-\s+\*\*(F-[A-Z0-9]+-[0-9]+\.[0-9]+)\b")
INCLUDE_RE = re.compile(r'#include\s+"([^"]+)"')
SOURCE_EXTS = {".h", ".hpp", ".c", ".cpp", ".mm", ".m"}
_CPP_COMMENT_OR_STR_RE = re.compile(
    r'(R"([^\s()\\]*)\([\s\S]*?\)\2"|"(?:\\.|[^"\\\n])*"|(?<![0-9A-Fa-f_])\'(?:\\.|[^\'\\\n]){1,4}\')|(//[^\n]*|/\*[\s\S]*?\*/)',
)
_DECL_SPEC_PREFIX_RE = re.compile(
    r"(?:^|[\s;{}])(?:void|bool|char|short|int|long|float|double|unsigned|signed|auto|constexpr|inline|static|virtual)\s+$"
)


_ALL_CALLS_RE = re.compile(
    r"(?<!\.)(?<!->)(?<![A-Za-z0-9_])([A-Za-z_][A-Za-z0-9_]*)\s*(?:<[^>\n]+>)?\s*\("
)


def _collect_non_member_calls(corpus: str) -> set[str]:
    found: set[str] = set()
    for m in _ALL_CALLS_RE.finditer(corpus):
        name = m.group(1)
        if name in _CPP_KEYWORDS:
            continue
        line_start = corpus.rfind("\n", 0, m.start()) + 1
        prefix = corpus[line_start : m.start()]
        if _DECL_SPEC_PREFIX_RE.search(prefix):
            continue
        found.add(name)
    return found


def _strip_cpp_comments(text: str) -> str:
    return _CPP_COMMENT_OR_STR_RE.sub(
        lambda m: m.group(1) if m.group(1) is not None else ("\n" * m.group(0).count("\n")),
        text,
    )


def _strip_cpp_comments_and_strings(text: str) -> str:
    return _CPP_COMMENT_OR_STR_RE.sub(
        lambda m: "\n" * m.group(0).count("\n"),
        text,
    )


def _strip_preprocessor_if0(text: str) -> str:
    """Drop inactive `#if 0` ... `#else`/`#elif`/`#endif` blocks while preserving line count."""
    out: list[str] = []
    # Stack entries: (is_if0_root, currently_dropping, seen_else)
    stack: list[list[bool]] = []
    dropping = 0
    if0_re = re.compile(r"^\s*#\s*if\s*\(?\s*0\s*\)?\s*$")
    if_re = re.compile(r"^\s*#\s*(?:if|ifdef|ifndef)\b")
    elif_re = re.compile(r"^\s*#\s*elif\b")
    else_re = re.compile(r"^\s*#\s*else\b")
    endif_re = re.compile(r"^\s*#\s*endif\b")
    for line in text.splitlines(keepends=True):
        nl = "\n" if line.endswith("\n") else ""
        if if0_re.match(line):
            stack.append([True, True, False])
            dropping += 1
            out.append(nl)
        elif if_re.match(line):
            stack.append([False, False, False])
            out.append(nl if dropping else line)
        elif else_re.match(line) and stack:
            top = stack[-1]
            if top[0] and not top[2]:
                top[2] = True
                if top[1]:
                    top[1] = False
                    dropping -= 1
            out.append(nl)
        elif elif_re.match(line) and stack:
            top = stack[-1]
            if top[0] and not top[2]:
                top[1] = False
                dropping -= 1
            out.append(nl)
        elif endif_re.match(line) and stack:
            top = stack.pop()
            if top[1]:
                dropping -= 1
            out.append(nl)
        else:
            out.append(nl if dropping else line)
    return "".join(out)


def _preprocess_for_include_scan(text: str) -> str:
    return _strip_preprocessor_if0(_strip_cpp_comments(text))


def _preprocess_for_call_scan(text: str) -> str:
    return _strip_preprocessor_if0(_strip_cpp_comments_and_strings(text))


_TU_EXTS = {".c", ".cpp", ".mm", ".m"}
_CPP_KEYWORDS = {
    "if", "for", "while", "switch", "return", "sizeof", "alignof",
    "static_assert", "decltype", "noexcept", "catch", "operator",
}


def _collect_reachable_source_files(repo_root: Path) -> set[Path] | None:
    """Return built TUs + transitively included src/include headers if compile_commands.json exists."""
    cc_files = sorted(repo_root.glob("build*/compile_commands.json"))
    if not cc_files:
        return None
    repo_resolved = repo_root.resolve()
    built_tus: set[Path] = set()
    for cc_path in cc_files:
        try:
            entries = json.loads(cc_path.read_text(encoding="utf-8", errors="ignore"))
        except (OSError, ValueError):
            continue
        if not isinstance(entries, list):
            continue
        for entry in entries:
            if not isinstance(entry, dict):
                continue
            raw_file = entry.get("file")
            raw_dir = entry.get("directory")
            if not isinstance(raw_file, str):
                continue
            cand = Path(raw_file)
            if not cand.is_absolute() and isinstance(raw_dir, str):
                cand = Path(raw_dir) / cand
            try:
                resolved = cand.resolve()
            except OSError:
                continue
            if not resolved.is_file() or resolved.suffix not in _TU_EXTS:
                continue
            try:
                rel = resolved.relative_to(repo_resolved)
            except ValueError:
                continue
            if rel.parts and rel.parts[0] in ("src", "include") and "generated" not in rel.parts:
                built_tus.add(resolved)
    if not built_tus:
        return None

    headers_by_name: dict[str, list[Path]] = {}
    for root_name in ("src", "include"):
        root = repo_resolved / root_name
        if not root.is_dir():
            continue
        for p in root.rglob("*"):
            if p.is_file() and p.suffix in {".h", ".hpp"} and "generated" not in p.parts:
                headers_by_name.setdefault(p.name, []).append(p)

    reachable: set[Path] = set(built_tus)
    queue: list[Path] = list(built_tus)
    while queue:
        cur = queue.pop()
        text = _preprocess_for_include_scan(cur.read_text(encoding="utf-8", errors="replace"))
        for match in INCLUDE_RE.finditer(text):
            inc_name = Path(match.group(1)).name
            for hdr in headers_by_name.get(inc_name, ()):
                if hdr not in reachable:
                    reachable.add(hdr)
                    queue.append(hdr)
    return reachable


def _collect_qualified_lean_defs(lean_sem_dir: Path) -> set[str]:
    defs: set[str] = set()
    if not lean_sem_dir.is_dir():
        return defs
    for p in sorted(lean_sem_dir.glob("*.lean")):
        cur_ns: list[str] = []
        for ln in p.read_text(encoding="utf-8", errors="ignore").splitlines():
            m_ns = re.match(r"^\s*namespace\s+([A-Za-z0-9_.]+)", ln)
            if m_ns:
                cur_ns.extend(m_ns.group(1).split("."))
                continue
            m_end = re.match(r"^\s*end\s+([A-Za-z0-9_.]+)", ln)
            if m_end:
                parts = m_end.group(1).split(".")
                if parts and cur_ns[-len(parts):] == parts:
                    del cur_ns[-len(parts):]
                continue
            m_def = re.match(r"^\s*(?:private\s+|protected\s+)?def\s+([A-Za-z0-9_.]+)\b", ln)
            if m_def:
                defs.add(".".join(cur_ns + [m_def.group(1)]))
    return defs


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


def scan_included_header_basenames(
    repo_root: Path, reachable_files: set[Path] | None = None
) -> set[str]:
    included: set[str] = set()
    for root_name in ("src", "include"):
        root = repo_root / root_name
        if not root.is_dir():
            continue
        for path in root.rglob("*"):
            if not path.is_file() or path.suffix not in SOURCE_EXTS:
                continue
            if "generated" in path.parts:
                continue
            if reachable_files is not None and path.resolve() not in reachable_files:
                continue
            text = _preprocess_for_include_scan(path.read_text(encoding="utf-8", errors="replace"))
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

    registered_api_gen_headers: set[str] = set()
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
        elif target_rel.endswith(".generated.hpp"):
            registered_api_gen_headers.add(target_rel)

    all_registered_gen_headers = registered_gen_headers | registered_api_gen_headers
    for root_name in ("src", "include"):
        scan_root = repo_root / root_name
        if scan_root.is_dir():
            for gen_path in sorted(scan_root.rglob("*.generated.hpp")):
                rel = gen_path.relative_to(repo_root).as_posix()
                if rel not in all_registered_gen_headers:
                    errors.append(f"unregistered generated header on disk: {rel}")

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
            elif dom_name in domains and lean_mod not in domains[dom_name].get("lean_modules", []):
                errors.append(
                    f"{rel}:{lineno}: @formal-binding lean module '{lean_mod}' is not registered under domain '{dom_name}'"
                )
        tla_ref = fields.get("tla")
        if tla_ref:
            if tla_ref not in tla_files:
                errors.append(f"{rel}:{lineno}: @formal-binding references missing TLA model '{tla_ref}'")
            elif dom_name in domains:
                tdom = domains[dom_name].get("tla_domain", "")
                if tdom and not tla_ref.startswith(f"formal/tla/{tdom}/"):
                    errors.append(
                        f"{rel}:{lineno}: @formal-binding TLA model '{tla_ref}' does not belong to domain '{dom_name}' tla_domain '{tdom}'"
                    )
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

    reachable_files = _collect_reachable_source_files(repo_root)
    included_basenames = scan_included_header_basenames(repo_root, reachable_files)
    for entry in manifest.get("generated_header", []):
        hdr_name = Path(entry["target"]).name
        if hdr_name not in included_basenames:
            errors.append(
                f"generated header {entry['target']} is not #include'd by any non-generated file in src/"
            )
    for hdr_rel in sorted(registered_api_gen_headers):
        hdr_name = Path(hdr_rel).name
        if hdr_name not in included_basenames:
            errors.append(
                f"generated API constants header {hdr_rel} is not #include'd by any non-generated file in src/ or include/"
            )
    for cpp_rel in sorted(registered_gen_incs):
        inc_name = Path(cpp_rel).name
        if inc_name not in included_basenames:
            errors.append(
                f"generated C++ table {cpp_rel} is not #include'd by any non-generated file in src/"
            )

    # 5b. Every exported free function in every generated header must be
    # transitively reachable from >= 1 built/reachable comment-, string-, and #if 0-stripped
    # non-member call site in non-generated src/ or include/.
    non_gen_src_chunks: list[str] = []
    for root_name in ("src", "include"):
        root = repo_root / root_name
        if not root.is_dir():
            continue
        for path in sorted(root.rglob("*")):
            if (
                path.is_file()
                and path.suffix in {".hpp", ".h", ".cpp", ".mm", ".c"}
                and "generated" not in path.parts
            ):
                if reachable_files is not None and path.resolve() not in reachable_files:
                    continue
                non_gen_src_chunks.append(
                    _preprocess_for_call_scan(path.read_text(encoding="utf-8", errors="ignore"))
                )
    non_gen_src_corpus = "\n".join(non_gen_src_chunks)
    direct_calls = _collect_non_member_calls(non_gen_src_corpus)
    fn_decl_re = re.compile(
        r"(?:static\s+)?(?:inline\s+constexpr|constexpr\s+inline|inline|constexpr|static\s+inline)"
        r"\s+[^\(\n;=]+?\b([A-Za-z_][A-Za-z0-9_]*)\s*\("
    )
    fn_split_re = re.compile(
        r"(?=(?:static\s+)?(?:inline\s+constexpr|constexpr\s+inline|inline|constexpr|static\s+inline)\s+)"
    )
    for entry in manifest.get("generated_header", []):
        hdr_path = repo_root / entry["target"]
        if not hdr_path.is_file():
            continue
        hdr_text = _strip_cpp_comments_and_strings(hdr_path.read_text(encoding="utf-8", errors="ignore"))
        fns = [name for name in fn_decl_re.findall(hdr_text) if name not in _CPP_KEYWORDS]
        fn_set = set(fns)
        direct: set[str] = fn_set & direct_calls
        blocks = fn_split_re.split(hdr_text)
        fn_body_calls: dict[str, set[str]] = {}
        for block in blocks:
            m = fn_decl_re.search(block)
            if m and m.group(1) not in _CPP_KEYWORDS:
                fn_body_calls[m.group(1)] = _collect_non_member_calls(block) & fn_set
        reachable = set(direct)
        changed = True
        while changed:
            changed = False
            for caller in list(reachable):
                for callee in fn_body_calls.get(caller, ()):
                    if callee not in reachable and callee != caller:
                        reachable.add(callee)
                        changed = True
        for fn_name in fns:
            if fn_name not in reachable:
                errors.append(
                    f"generated function {entry['target']}::{fn_name} has 0 callers in src/"
                )

    # 5c. Audit `// @lean-extracted: <LeanConst>` kernel-extracted functions in generated headers.
    lean_extract_re = re.compile(r"^//\s*@lean-extracted:\s*([A-Za-z0-9_.]+)\s*$", re.MULTILINE)
    lean_sem_dir = repo_root / lean_dir / "Dxmt9Semantics"
    qualified_defs = _collect_qualified_lean_defs(lean_sem_dir)
    lean_extracted_count = 0
    for entry in manifest.get("generated_header", []):
        hdr_path = repo_root / entry["target"]
        if not hdr_path.is_file():
            continue
        hdr_text = hdr_path.read_text(encoding="utf-8", errors="ignore")
        for full_name in lean_extract_re.findall(hdr_text):
            lean_extracted_count += 1
            if full_name not in qualified_defs:
                errors.append(
                    f"generated header {entry['target']} cites @lean-extracted '{full_name}' "
                    f"whose qualified def was not found in formal/lean/Dxmt9Semantics/"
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
