#!/usr/bin/env python3
"""Proof-layer runner for formal/ (Lean 4 + TLA+/TLC, R-VERIF-41.2, R-VERIF-41.7).

Reads `formal/MANIFEST.toml` and `formal/tla/MANIFEST.toml`.
Exits 77 (Meson SKIP) locally when optional toolchains (`lake`, `tlc`/`java`)
are absent; fails with exit 1 when `--strict` is specified.
"""

from __future__ import annotations

import argparse
from collections import deque
from dataclasses import dataclass
import fnmatch
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import tomllib
import urllib.request


REPO_ROOT = Path(__file__).resolve().parents[1]
MANIFEST_PATH = REPO_ROOT / "formal/MANIFEST.toml"
ALLOWED_AXIOMS = {"propext", "Classical.choice", "Quot.sound"}
FORBIDDEN_SORRY_RE = re.compile(r"(^|[^A-Za-z0-9_])(sorry|admit)([^A-Za-z0-9_]|$)")
FORBIDDEN_AXIOM_RE = re.compile(r"^[ \t]*axiom[ \t]+")
PROOF_ONLY_MODULE_NAMES = frozenset({"AxiomAudit", "StatementsAudit", "NegativeControls"})
PROOF_ONLY_MODULE_SUFFIXES = ("Proofs", "Proof", "Lemmas", "Sound")
CODEGEN_EXE_TARGETS = frozenset({"dxmt9-semantics-codegen"})
_LAKE_EXE_RE = re.compile(
    r"^\s*lean_exe\s+(?:«([^»]+)»|\"([^\"]+)\"|([A-Za-z0-9_.-]+))\s+where\b"
    r"(?:(?!^\s*(?:lean_exe|lean_lib|package)\b)[\s\S])*?^\s*root\s*:=\s*`([A-Za-z0-9_.']+)",
    re.MULTILINE,
)
_LEAN_IMPORT_RE = re.compile(
    r"^\s*(?:(?:public|private|meta)\s+)*import(?:\s+all)?\s+([A-Za-z0-9_.']+)"
)
FORBIDDEN_TLAPS_OMITTED_RE = re.compile(r"\bOMITTED\b")
FORBIDDEN_TLAPS_AXIOM_RE = re.compile(r"^[ \t]*(?:AXIOM|ASSUMPTION)\b", re.MULTILINE)
TLAPS_OBLIGATIONS_RE = re.compile(r"\[INFO\]: All (\d+) obligations? proved\.")
TLAPS_OMITTED_WARN_RE = re.compile(r"\[WARNING\]:.*omitted", re.IGNORECASE)
TLAPS_ERROR_RE = re.compile(r"\[ERROR\]")
PINNED_TLA2TOOLS_VERSION = "v1.7.4"
PINNED_TLA2TOOLS_URL = (
    f"https://github.com/tlaplus/tlaplus/releases/download/{PINNED_TLA2TOOLS_VERSION}/tla2tools.jar"
)
PINNED_TLA2TOOLS_SHA256 = "936a262061c914694dfd669a543be24573c45d5aa0ff20a8b96b23d01e050e88"


def _load_toml(path: Path) -> dict:
    return tomllib.loads(path.read_text(encoding="utf-8"))


def _find_lake() -> str | None:
    lake = shutil.which("lake")
    if lake:
        return lake
    elan_lake = Path.home() / ".elan" / "bin" / "lake"
    if elan_lake.is_file() and os.access(elan_lake, os.X_OK):
        return str(elan_lake)
    return None


def _find_tlapm() -> str | None:
    # Always resolve symlinks: invoking ~/opt/tlapm (symlink -> tlpas/bin/tlapm)
    # makes tlapm derive the wrong library_path and fail to locate TLAPS.tla.
    candidates: list[Path] = []
    env_bin = os.environ.get("TLAPM_BIN", "")
    if env_bin:
        candidates.append(Path(env_bin))
    path_bin = shutil.which("tlapm")
    if path_bin:
        candidates.append(Path(path_bin))
    home = Path.home()
    candidates.extend([
        home / "opt/tlpas/bin/tlapm",
        home / "opt/tlaps/bin/tlapm",
        home / "opt/tlapm",
        Path("/usr/local/bin/tlapm"),
        Path("/opt/homebrew/bin/tlapm"),
    ])
    for cand in candidates:
        resolved = cand.resolve()
        if resolved.is_file() and os.access(resolved, os.X_OK):
            return str(resolved)
    return None


def _strip_tla_comments(text: str) -> str:
    out: list[str] = []
    i = 0
    n = len(text)
    block_depth = 0
    in_string = False
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if block_depth > 0:
            if ch == "(" and nxt == "*":
                block_depth += 1
                i += 2
                continue
            if ch == "*" and nxt == ")":
                block_depth -= 1
                out.append(" ")
                i += 2
                continue
            if ch == "\n":
                out.append("\n")
            i += 1
            continue
        if in_string:
            out.append(ch)
            if ch == "\\" and nxt:
                out.append(nxt)
                i += 2
                continue
            if ch == '"':
                in_string = False
            i += 1
            continue
        if ch == "\\":
            if nxt == "*":
                while i < n and text[i] != "\n":
                    i += 1
                continue
            out.append(ch)
            i += 1
            continue
        if ch == "(" and nxt == "*":
            block_depth = 1
            i += 2
            continue
        if ch == '"':
            in_string = True
        out.append(ch)
        i += 1
    return "".join(out)


def _audit_tlaps_source(proof_path: Path, required_theorems: list[str]) -> list[str]:
    errors: list[str] = []
    stripped = _strip_tla_comments(proof_path.read_text(encoding="utf-8"))
    if FORBIDDEN_TLAPS_OMITTED_RE.search(stripped):
        errors.append(f"{proof_path.name}: forbidden OMITTED proof step")
    if FORBIDDEN_TLAPS_AXIOM_RE.search(stripped):
        errors.append(f"{proof_path.name}: forbidden AXIOM/ASSUMPTION declaration in proof module")
    for req in required_theorems:
        pat = re.compile(rf"^[ \t]*(?:THEOREM|LEMMA)[ \t]+{re.escape(req)}\b", re.MULTILINE)
        if not pat.search(stripped):
            errors.append(f"{proof_path.name}: missing required theorem/lemma '{req}'")
    return errors


def validate_tlaps_inventory(tla_dir: Path, tla_manifest: dict) -> list[str]:
    errors: list[str] = []
    known_models = {(m["domain"], m["name"]) for m in tla_manifest.get("model", [])}
    entries = tla_manifest.get("tlaps", [])
    expected_proofs: set[str] = set()
    for entry in entries:
        dom = entry["domain"]
        model = entry["model"]
        proof = entry["proof"]
        rel_proof = f"{dom}/{proof}.tla"
        if (dom, model) not in known_models:
            errors.append(f"tlaps entry references unknown model: {dom}/{model}")
        if rel_proof in expected_proofs:
            errors.append(f"duplicate tlaps proof entry: {rel_proof}")
        expected_proofs.add(rel_proof)
        if not (tla_dir / rel_proof).is_file():
            errors.append(f"missing TLAPS proof file: {rel_proof}")
    actual_proofs = {p.relative_to(tla_dir).as_posix() for p in tla_dir.rglob("*_Proofs.tla")}
    extra_proofs = sorted(actual_proofs - expected_proofs)
    if extra_proofs:
        errors.append(f"unlisted on-disk TLAPS proof modules: {extra_proofs[:10]}")
    return errors


def _collect_declared_theorems(lean_dir: Path, proof_modules: list[str]) -> set[str]:
    declared: set[str] = set()
    ns_re = re.compile(r"^\s*namespace\s+([A-Za-z0-9_.']+)\s*$")
    sec_re = re.compile(r"^\s*section(?:\s+([A-Za-z0-9_.']+))?\s*$")
    mutual_re = re.compile(r"^\s*mutual\s*$")
    end_re = re.compile(r"^\s*end(?:\s+([A-Za-z0-9_.']+))?\s*$")
    thm_re = re.compile(
        r"^\s*(?:@\[[^\]]*\]\s*)*(?:(?:private|protected|noncomputable)\s+)*"
        r"(?:theorem|lemma)\s+([A-Za-z0-9_.']+)"
    )
    for rel in proof_modules:
        mod_path = lean_dir / rel
        if not mod_path.is_file():
            continue
        text = mod_path.read_text(encoding="utf-8", errors="ignore")
        # Stack of (kind, name_parts) where kind is "ns" or "sec".
        scopes: list[tuple[str, list[str]]] = []
        ns_parts: list[str] = []
        in_block_comment = 0
        for raw_ln in text.splitlines():
            ln = raw_ln
            if in_block_comment > 0:
                if "-/" in ln:
                    in_block_comment -= ln.count("-/")
                    if in_block_comment < 0:
                        in_block_comment = 0
                continue
            stripped = ln.strip()
            if stripped.startswith("/-"):
                opens = stripped.count("/-")
                closes = stripped.count("-/")
                if opens > closes:
                    in_block_comment += opens - closes
                continue
            if "--" in ln:
                ln = ln.split("--", 1)[0]
            m_ns = ns_re.match(ln)
            if m_ns:
                parts = m_ns.group(1).split(".")
                scopes.append(("ns", parts))
                ns_parts.extend(parts)
                continue
            m_sec = sec_re.match(ln)
            if m_sec:
                parts = m_sec.group(1).split(".") if m_sec.group(1) else []
                scopes.append(("sec", parts))
                continue
            if mutual_re.match(ln):
                scopes.append(("mutual", []))
                continue
            m_end = end_re.match(ln)
            if m_end:
                end_parts = m_end.group(1).split(".") if m_end.group(1) else []
                if scopes:
                    kind, sparts = scopes[-1]
                    if not end_parts or sparts == end_parts:
                        scopes.pop()
                        if kind == "ns" and len(sparts) <= len(ns_parts):
                            del ns_parts[-len(sparts) :]
                continue
            m_thm = thm_re.match(ln)
            if m_thm:
                raw_name = m_thm.group(1)
                if raw_name.startswith("_root_."):
                    declared.add(raw_name.removeprefix("_root_."))
                elif ns_parts:
                    declared.add(".".join(ns_parts + [raw_name]))
                else:
                    declared.add(raw_name)
    return declared


def _audit_axioms(
    label: str,
    output: str,
    min_theorems: int,
    *,
    required_theorems: tuple[str, ...] | list[str] = (),
    declared_theorems: set[str] | None = None,
) -> tuple[bool, int]:
    collapsed = re.sub(r",\n\s+", ", ", output)
    lines = [ln.strip() for ln in collapsed.splitlines() if ln.strip()]
    seen_theorems: set[str] = set()
    for ln in lines:
        m_none = re.match(r"^'([^']+)' does not depend on any axioms$", ln)
        if m_none:
            thm = m_none.group(1)
            axioms: set[str] = set()
        else:
            m = re.match(r"^'([^']+)' depends on axioms: \[([^\]]*)\]$", ln)
            if not m:
                print(f"prove(lean:{label}): unexpected AxiomAudit line: {ln}", file=sys.stderr)
                return False, len(seen_theorems)
            thm, raw = m.group(1), m.group(2)
            axioms = {a.strip() for a in raw.split(",") if a.strip()}
        if not thm.startswith("Dxmt9"):
            print(
                f"prove(lean:{label}): theorem {thm!r} does not start with 'Dxmt9'",
                file=sys.stderr,
            )
            return False, len(seen_theorems)
        if thm in seen_theorems:
            print(
                f"prove(lean:{label}): duplicate audited theorem {thm!r}",
                file=sys.stderr,
            )
            return False, len(seen_theorems)
        if declared_theorems is not None and thm not in declared_theorems:
            print(
                f"prove(lean:{label}): audited name {thm!r} is not a declared theorem/lemma in proof_modules",
                file=sys.stderr,
            )
            return False, len(seen_theorems)
        bad = sorted(axioms - ALLOWED_AXIOMS)
        if bad:
            print(f"prove(lean:{label}): forbidden axioms {bad} in {thm}", file=sys.stderr)
            return False, len(seen_theorems)
        seen_theorems.add(thm)
    for req in required_theorems:
        if req not in seen_theorems:
            print(
                f"prove(lean:{label}): missing required theorem {req!r}",
                file=sys.stderr,
            )
            return False, len(seen_theorems)
    count = len(seen_theorems)
    if count < min_theorems:
        print(
            f"prove(lean:{label}): expected >= {min_theorems} audited theorems, got {count}",
            file=sys.stderr,
        )
        return False, count
    return True, count


def _strip_lean_comments(text: str) -> str:
    """Strip Lean line (`--`) and nested block (`/- ... -/`) comments while preserving newlines."""
    out: list[str] = []
    i = 0
    n = len(text)
    block_depth = 0
    in_string = False
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if block_depth > 0:
            if ch == "/" and nxt == "-":
                block_depth += 1
                i += 2
                continue
            if ch == "-" and nxt == "/":
                block_depth -= 1
                out.append(" ")
                i += 2
                continue
            if ch == "\n":
                out.append("\n")
            i += 1
            continue
        if in_string:
            out.append(ch)
            if ch == "\\" and nxt:
                out.append(nxt)
                i += 2
                continue
            if ch == '"':
                in_string = False
            i += 1
            continue
        if ch == "-" and nxt == "-":
            while i < n and text[i] != "\n":
                i += 1
            continue
        if ch == "/" and nxt == "-":
            block_depth = 1
            i += 2
            continue
        if ch == '"':
            in_string = True
        out.append(ch)
        i += 1
    return "".join(out)


def _parse_lakefile_exes(lean_dir: Path) -> dict[str, str]:
    lakefile = lean_dir / "lakefile.lean"
    if not lakefile.is_file():
        return {}
    stripped = _strip_lean_comments(lakefile.read_text(encoding="utf-8"))
    exes: dict[str, str] = {}
    for m in _LAKE_EXE_RE.finditer(stripped):
        target = m.group(1) or m.group(2) or m.group(3)
        root = m.group(4)
        if target and root:
            exes[target] = root
    return exes


def _extract_lean_imports(lean_file: Path) -> list[str]:
    stripped = _strip_lean_comments(lean_file.read_text(encoding="utf-8"))
    imports: list[str] = []
    for line in stripped.splitlines():
        m = _LEAN_IMPORT_RE.match(line)
        if m:
            imports.append(m.group(1))
    return imports


def _is_proof_only_module(mod: str, extra_forbidden: list[str] | tuple[str, ...] = ()) -> bool:
    leaf = mod.rsplit(".", 1)[-1]
    if leaf in PROOF_ONLY_MODULE_NAMES:
        return True
    if any(leaf.endswith(suf) for suf in PROOF_ONLY_MODULE_SUFFIXES):
        return True
    for pat in extra_forbidden:
        if mod == pat or leaf == pat or fnmatch.fnmatch(mod, pat) or fnmatch.fnmatch(leaf, pat):
            return True
    return False


def _audit_statements_files(lean_dir: Path, suite: dict) -> list[str]:
    errors: list[str] = []
    for rel in suite.get("statements_audit", []):
        path = lean_dir / rel
        if not path.is_file():
            errors.append(f"missing statements_audit file: {path}")
            continue
        text = path.read_text(encoding="utf-8")
        for idx, line in enumerate(text.splitlines(), start=1):
            if FORBIDDEN_SORRY_RE.search(line):
                errors.append(f"forbidden sorry/admit at {rel}:{idx}")
            if FORBIDDEN_AXIOM_RE.search(line):
                errors.append(f"forbidden custom axiom at {rel}:{idx}")
    return errors


def _resolve_suite_runtime_exes(
    lean_dir: Path, suite: dict
) -> tuple[list[tuple[str, str, bool]], list[str]]:
    """Return list of (exe_name, root_module, allow_import_lean) and resolution errors."""
    lake_exes = _parse_lakefile_exes(lean_dir)
    suite_allow_lean = bool(suite.get("allow_import_lean", False))
    raw = suite.get("runtime_exes")
    resolved: list[tuple[str, str, bool]] = []
    errors: list[str] = []

    if isinstance(raw, dict):
        for target, root in raw.items():
            resolved.append((str(target), str(root), suite_allow_lean))
        return resolved, errors

    if isinstance(raw, list) and raw:
        for item in raw:
            if isinstance(item, dict):
                target = str(item.get("target") or item.get("name") or "")
                root = str(item.get("root") or lake_exes.get(target, ""))
                allow_lean = bool(item.get("allow_import_lean", suite_allow_lean))
                if not target or not root:
                    errors.append(f"runtime_exes entry missing target or root module: {item!r}")
                    continue
                resolved.append((target, root, allow_lean))
            elif isinstance(item, str):
                if ":" in item:
                    target, root = item.split(":", 1)
                    resolved.append((target.strip(), root.strip(), suite_allow_lean))
                elif "=" in item:
                    target, root = item.split("=", 1)
                    resolved.append((target.strip(), root.strip(), suite_allow_lean))
                else:
                    target = item.strip()
                    root = lake_exes.get(target, "")
                    if not root:
                        errors.append(
                            f"runtime exe '{target}' has no root module in lakefile.lean"
                        )
                        continue
                    resolved.append((target, root, suite_allow_lean))
        return resolved, errors

    for tgt in suite.get("lake_targets", []):
        if tgt in CODEGEN_EXE_TARGETS:
            continue
        if tgt in lake_exes:
            resolved.append((tgt, lake_exes[tgt], suite_allow_lean))
    return resolved, errors


def _rsp_object_module_name(token: str) -> str | None:
    norm = token.replace("\\", "/")
    for suffix in (".c.o.export", ".c.o", ".o"):
        if norm.endswith(suffix):
            stem = norm[: -len(suffix)]
            for marker in ("/.lake/build/ir/", "/build/ir/", "/ir/"):
                if marker in stem:
                    return stem.split(marker, 1)[1].replace("/", ".")
            return Path(stem).name
    return None


def _audit_runtime_isolation(lean_dir: Path, suite: dict) -> list[str]:
    """Audit R-VERIF-17.3 runtime/proof separation for non-codegen lean_exe targets.

    Checks:
      1. Transitive Lean import closure from each runtime exe's root module
         contains no proof-only modules (`AxiomAudit`, `StatementsAudit`,
         `NegativeControls`, `*Proofs`, `*Proof`, `*Lemmas`, `*Sound`, plus
         optional per-suite `forbidden_runtime_imports`).
      2. No transitive `import Lean` / `import Lean.*` on non-codegen executables
         (`allow_import_lean = false` by default).
      3. `.lake/build/bin/<exe>.rsp` and `.lake/build/ir/<exe>.rsp` (when present)
         contain no proof-only `.c.o`/`.c.o.export`/`.o` object files.
    """
    errors: list[str] = []
    extra_forbidden = list(suite.get("forbidden_runtime_imports", []))
    runtime_exes, resolve_errors = _resolve_suite_runtime_exes(lean_dir, suite)
    errors.extend(resolve_errors)

    for exe_name, root_mod, allow_import_lean in runtime_exes:
        root_path = lean_dir / (root_mod.replace(".", "/") + ".lean")
        if not root_path.is_file():
            errors.append(
                f"runtime exe '{exe_name}' root module file not found: {root_path}"
            )
            continue

        visited: set[str] = {root_mod}
        queue: deque[tuple[str, list[str]]] = deque([(root_mod, [root_mod])])
        while queue:
            cur_mod, chain = queue.popleft()
            if _is_proof_only_module(cur_mod, extra_forbidden):
                errors.append(
                    f"runtime exe '{exe_name}' transitively imports proof-only module "
                    f"'{cur_mod}' (chain: {' -> '.join(chain)})"
                )
            if not allow_import_lean and (cur_mod == "Lean" or cur_mod.startswith("Lean.")):
                errors.append(
                    f"runtime exe '{exe_name}' transitively imports '{cur_mod}' "
                    f"(chain: {' -> '.join(chain)}); `import Lean` is forbidden on non-codegen executables"
                )

            cur_path = lean_dir / (cur_mod.replace(".", "/") + ".lean")
            if not cur_path.is_file():
                continue
            for imp in _extract_lean_imports(cur_path):
                if imp in visited:
                    continue
                visited.add(imp)
                queue.append((imp, [*chain, imp]))

        for rsp_rel in (
            Path(".lake/build/bin") / f"{exe_name}.rsp",
            Path(".lake/build/ir") / f"{exe_name}.rsp",
        ):
            rsp_path = lean_dir / rsp_rel
            if not rsp_path.is_file():
                continue
            for raw_line in rsp_path.read_text(encoding="utf-8", errors="ignore").splitlines():
                line = raw_line.strip()
                if not line:
                    continue
                try:
                    tokens = shlex.split(line)
                except ValueError:
                    tokens = [line.strip('"').strip("'")]
                for tok in tokens:
                    obj_mod = _rsp_object_module_name(tok)
                    if obj_mod is None:
                        continue
                    if _is_proof_only_module(obj_mod, extra_forbidden):
                        errors.append(
                            f"runtime exe '{exe_name}' link rsp ({rsp_rel.as_posix()}) "
                            f"includes proof-only object '{tok}' (module '{obj_mod}')"
                        )

    return errors


def run_runtime_isolation(manifest: dict, suite_names: list[str]) -> int:
    lean_dir = REPO_ROOT / manifest["meta"]["lean_dir"]
    suites = {s["name"]: s for s in manifest["lean_suite"]}
    selected = list(suites.keys()) if suite_names == ["all"] else suite_names
    for name in selected:
        if name not in suites:
            print(f"formal/prove: unknown lean suite: {name}", file=sys.stderr)
            return 2

    failed = False
    for name in selected:
        errs = _audit_runtime_isolation(lean_dir, suites[name])
        if errs:
            failed = True
            for err in errs:
                print(f"formal/prove(lean:{name}): {err}", file=sys.stderr)
        else:
            print(f"prove(lean:{name}): runtime isolation PASS")
    return 1 if failed else 0


def run_lean(
    manifest: dict,
    suite_names: list[str],
    *,
    strict: bool,
    check_runtime_isolation: bool = False,
) -> int:
    lake = _find_lake()
    if lake is None:
        msg = "formal/prove: lake/lean4 toolchain not installed"
        if strict:
            print(f"{msg} (--strict: failing)", file=sys.stderr)
            return 1
        print(f"{msg}; skipping (exit 77)", file=sys.stderr)
        return 77

    env = os.environ.copy()
    lake_parent = str(Path(lake).parent)
    if lake_parent not in env.get("PATH", "").split(os.pathsep):
        env["PATH"] = f"{lake_parent}{os.pathsep}{env.get('PATH', '')}"

    lean_dir = REPO_ROOT / manifest["meta"]["lean_dir"]
    suites = {s["name"]: s for s in manifest["lean_suite"]}
    selected = list(suites.keys()) if suite_names == ["all"] else suite_names
    for name in selected:
        if name not in suites:
            print(f"formal/prove: unknown lean suite: {name}", file=sys.stderr)
            return 2

    # 1. File presence & static sorry/admit/axiom scan
    for name in selected:
        suite = suites[name]
        for rel in suite["required_files"]:
            if not (lean_dir / rel).is_file():
                print(f"formal/prove(lean:{name}): missing required file: {lean_dir / rel}", file=sys.stderr)
                return 1
        for rel in suite["proof_modules"]:
            mod_path = lean_dir / rel
            text = mod_path.read_text(encoding="utf-8")
            for idx, line in enumerate(text.splitlines(), start=1):
                if FORBIDDEN_SORRY_RE.search(line):
                    print(
                        f"formal/prove(lean:{name}): forbidden sorry/admit at {rel}:{idx}",
                        file=sys.stderr,
                    )
                    return 1
                if FORBIDDEN_AXIOM_RE.search(line):
                    print(
                        f"formal/prove(lean:{name}): forbidden custom axiom at {rel}:{idx}",
                        file=sys.stderr,
                    )
                    return 1
        stmt_errors = _audit_statements_files(lean_dir, suite)
        if stmt_errors:
            for err in stmt_errors:
                print(f"formal/prove(lean:{name}): {err}", file=sys.stderr)
            return 1

    # 2. Build targets (deduplicated preserving order)
    build_targets: list[str] = []
    for name in selected:
        for tgt in suites[name]["lake_targets"]:
            if tgt not in build_targets:
                build_targets.append(tgt)
    build_res = subprocess.run([lake, "build", *build_targets], cwd=lean_dir, env=env)
    if build_res.returncode != 0:
        return build_res.returncode

    # 3. Axiom audits, statements audits, runtime isolation, & oracle smokes
    for name in selected:
        suite = suites[name]
        declared_theorems = _collect_declared_theorems(lean_dir, suite["proof_modules"])
        for audit in suite.get("axiom_audit", []):
            res = subprocess.run(
                [lake, "env", "lean", audit["file"]],
                cwd=lean_dir,
                env=env,
                capture_output=True,
                text=True,
            )
            combined = res.stdout + res.stderr
            if res.returncode != 0:
                sys.stderr.write(combined)
                return res.returncode
            ok, count = _audit_axioms(
                f"{name}:{audit['file']}",
                combined,
                audit["min_theorems"],
                required_theorems=audit.get("required_theorems", ()),
                declared_theorems=declared_theorems,
            )
            if not ok:
                return 1
            print(f"prove(lean:{name}): {audit['file']} PASS ({count} core-only theorems)")

        for rel in suite.get("statements_audit", []):
            res = subprocess.run(
                [lake, "env", "lean", rel],
                cwd=lean_dir,
                env=env,
                capture_output=True,
                text=True,
            )
            combined = res.stdout + res.stderr
            if res.returncode != 0:
                sys.stderr.write(combined)
                print(
                    f"formal/prove(lean:{name}): statements_audit failed for {rel} (exit {res.returncode})",
                    file=sys.stderr,
                )
                return res.returncode
            print(f"prove(lean:{name}): {rel} PASS")

        if check_runtime_isolation or suite.get("runtime_isolation_check", False):
            iso_errors = _audit_runtime_isolation(lean_dir, suite)
            if iso_errors:
                for err in iso_errors:
                    print(f"formal/prove(lean:{name}): {err}", file=sys.stderr)
                return 1
            print(f"prove(lean:{name}): runtime isolation PASS")

        for smoke in suite.get("oracle_smoke", []):
            oracle_bin = lean_dir / ".lake/build/bin" / smoke["binary"]
            if not oracle_bin.is_file() or not os.access(oracle_bin, os.X_OK):
                print(f"formal/prove(lean:{name}): missing oracle binary: {oracle_bin}", file=sys.stderr)
                return 1
            sres = subprocess.run(
                [str(oracle_bin)],
                input=smoke["input"],
                capture_output=True,
                text=True,
            )
            if sres.returncode != 0:
                sys.stderr.write(sres.stderr)
                return sres.returncode
            actual = sres.stdout.rstrip("\n")
            expected = smoke["expected"].rstrip("\n")
            if actual != expected:
                print(f"formal/prove(lean:{name}): oracle smoke mismatch for {smoke['binary']}", file=sys.stderr)
                print(f"--- expected ---\n{expected}\n--- got ---\n{actual}", file=sys.stderr)
                return 1
            print(f"prove(lean:{name}): {smoke['binary']} smoke PASS")

        if suite.get("check_codegen", False):
            for scope_flag in ("--constants", "--lean"):
                cmd = ["bash", str(REPO_ROOT / "scripts/run_python.sh"),
                       str(REPO_ROOT / "formal/generator/generate.py"), "--check", scope_flag]
                if strict and scope_flag == "--lean":
                    cmd.append("--strict")
                rc = subprocess.run(cmd, cwd=REPO_ROOT, env=env).returncode
                if rc != 0:
                    return rc

    return 0


def _resolve_tlc(temp_dir: Path, *, strict: bool) -> list[str] | int:
    allow_unpinned = os.environ.get("DXMT9_ALLOW_UNPINNED_TLC", "") == "1"
    env_jar = os.environ.get("TLA2TOOLS_JAR", "")
    if env_jar and Path(env_jar).is_file():
        java = shutil.which("java")
        if java:
            digest = hashlib.sha256(Path(env_jar).read_bytes()).hexdigest()
            if digest != PINNED_TLA2TOOLS_SHA256:
                msg = (
                    f"formal/prove(tla): TLA2TOOLS_JAR SHA-256 {digest} != pinned "
                    f"{PINNED_TLA2TOOLS_VERSION} {PINNED_TLA2TOOLS_SHA256}"
                )
                if not allow_unpinned:
                    print(f"{msg} (set DXMT9_ALLOW_UNPINNED_TLC=1 to override)", file=sys.stderr)
                    return 1
                print(f"WARNING: {msg}", file=sys.stderr)
            return [java, "-cp", env_jar, "tlc2.TLC"]
    tlc = shutil.which("tlc")
    if tlc:
        msg = f"formal/prove(tla): using unpinned PATH tlc ({tlc}) instead of pinned {PINNED_TLA2TOOLS_VERSION} jar"
        if strict and not allow_unpinned:
            print(f"{msg} (--strict; set DXMT9_ALLOW_UNPINNED_TLC=1 to override)", file=sys.stderr)
            return 1
        print(f"WARNING: {msg}", file=sys.stderr)
        return [tlc]
    java = shutil.which("java")
    if not java:
        msg = "formal/prove(tla): neither tlc nor java is installed"
        if strict:
            print(f"{msg} (--strict: failing)", file=sys.stderr)
            return 1
        print(f"{msg}; skipping (exit 77)", file=sys.stderr)
        return 77
    if strict:
        print(
            "formal/prove(tla): TLA2TOOLS_JAR unset and tlc not installed (--strict: failing)",
            file=sys.stderr,
        )
        return 1
    jar_path = temp_dir / "tla2tools.jar"
    urllib.request.urlretrieve(PINNED_TLA2TOOLS_URL, jar_path)
    digest = hashlib.sha256(jar_path.read_bytes()).hexdigest()
    if digest != PINNED_TLA2TOOLS_SHA256:
        print(
            f"formal/prove(tla): SHA-256 mismatch for tla2tools.jar {PINNED_TLA2TOOLS_VERSION}: "
            f"expected {PINNED_TLA2TOOLS_SHA256}, got {digest}",
            file=sys.stderr,
        )
        return 1
    return [java, "-cp", str(jar_path), "tlc2.TLC"]


def validate_tla_inventory(tla_dir: Path, tla_manifest: dict) -> list[str]:
    errors: list[str] = []
    counts = tla_manifest["counts"]
    models = tla_manifest["model"]
    progress = tla_manifest["progress"]
    ces = tla_manifest["counterexample"]

    if len(models) != counts["safety"]:
        errors.append(f"safety count mismatch: {len(models)} != {counts['safety']}")
    if len(progress) != counts["progress"]:
        errors.append(f"progress count mismatch: {len(progress)} != {counts['progress']}")
    if len(ces) != counts["counterexample"]:
        errors.append(f"counterexample count mismatch: {len(ces)} != {counts['counterexample']}")
    if len(models) + len(progress) + len(ces) != counts["total"]:
        errors.append("total count mismatch in formal/tla/MANIFEST.toml")

    expected_cfgs: set[str] = set()
    for m in models:
        rel_tla = f"{m['domain']}/{m['name']}.tla"
        rel_cfg = f"{m['domain']}/{m['name']}.cfg"
        if rel_cfg in expected_cfgs:
            errors.append(f"duplicate safety cfg: {rel_cfg}")
        expected_cfgs.add(rel_cfg)
        if not (tla_dir / rel_tla).is_file():
            errors.append(f"missing TLA spec: {rel_tla}")
        if not (tla_dir / rel_cfg).is_file():
            errors.append(f"missing TLA cfg: {rel_cfg}")

    for p in progress:
        rel_tla = f"{p['domain']}/{p['model']}.tla"
        rel_cfg = f"{p['domain']}/{p['config']}"
        if rel_cfg in expected_cfgs:
            errors.append(f"duplicate progress cfg: {rel_cfg}")
        expected_cfgs.add(rel_cfg)
        if not (tla_dir / rel_tla).is_file() or not (tla_dir / rel_cfg).is_file():
            errors.append(f"missing progress pair: {rel_tla} + {rel_cfg}")

    for c in ces:
        rel_tla = f"{c['domain']}/{c['model']}.tla"
        rel_cfg = f"{c['domain']}/{c['model']}{c['suffix']}.cfg"
        if rel_cfg in expected_cfgs:
            errors.append(f"duplicate counterexample cfg: {rel_cfg}")
        expected_cfgs.add(rel_cfg)
        if c.get("expected", "").strip() in {"Safety is violated", "Invariant Safety is violated"}:
            errors.append(f"bare Safety counterexample expectation not allowed: {rel_cfg}")
        if not (tla_dir / rel_tla).is_file() or not (tla_dir / rel_cfg).is_file():
            errors.append(f"missing counterexample pair: {rel_tla} + {rel_cfg}")

    actual_cfgs = {p.relative_to(tla_dir).as_posix() for p in tla_dir.rglob("*.cfg")}
    missing = sorted(expected_cfgs - actual_cfgs)
    extra = sorted(actual_cfgs - expected_cfgs)
    if missing:
        errors.append(f"missing on-disk cfgs: {missing[:10]}")
    if extra:
        errors.append(f"unlisted on-disk cfgs: {extra[:10]}")

    gen_dir = tla_dir / tla_manifest["generated"]["dir"]
    for table in tla_manifest["generated"]["tables"]:
        if not (gen_dir / table).is_file():
            errors.append(f"missing generated TLA table: {table}")

    errors.extend(validate_tlaps_inventory(tla_dir, tla_manifest))
    return errors


def run_tla(
    manifest: dict,
    *,
    domain: str | None,
    model_filter: str | None,
    inventory_only: bool,
    strict: bool,
) -> int:
    # 1. Check transitional C++->TLA+ generated helper tables first
    rc = subprocess.run(
        ["bash", str(REPO_ROOT / "scripts/run_python.sh"),
         str(REPO_ROOT / "formal/generator/generate.py"), "--check", "--tla"],
        cwd=REPO_ROOT,
    ).returncode
    if rc != 0:
        return rc

    tla_dir = REPO_ROOT / manifest["meta"]["tla_dir"]
    tla_manifest = _load_toml(REPO_ROOT / manifest["meta"]["tla_manifest"])
    inv_errors = validate_tla_inventory(tla_dir, tla_manifest)
    if inv_errors:
        for err in inv_errors:
            print(f"formal/prove(tla): {err}", file=sys.stderr)
        return 1

    def match_item(dom: str, name: str) -> bool:
        if domain and dom != domain:
            return False
        if model_filter and name != model_filter:
            return False
        return True

    if domain or model_filter:
        matched = (
            sum(1 for m in tla_manifest["model"] if match_item(m["domain"], m["name"]))
            + sum(1 for p in tla_manifest["progress"] if match_item(p["domain"], p["model"]))
            + sum(1 for c in tla_manifest["counterexample"] if match_item(c["domain"], c["model"]))
        )
        if matched == 0:
            print(
                f"formal/prove(tla): filter matched 0 configs "
                f"(domain={domain!r}, model={model_filter!r})",
                file=sys.stderr,
            )
            return 1

    counts = tla_manifest["counts"]
    print(
        f"prove(tla): inventory PASS ({counts['safety']} safety + {counts['progress']} progress "
        f"+ {counts['counterexample']} counterexamples = {counts['total']} configs)"
    )
    if inventory_only:
        return 0

    workers = os.environ.get("DXMT9_TLC_WORKERS", "auto")
    gen_dir = tla_dir / tla_manifest["generated"]["dir"]
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        tlc_or_rc = _resolve_tlc(tmp_path, strict=strict)
        if isinstance(tlc_or_rc, int):
            return tlc_or_rc
        tlc_cmd = tlc_or_rc
        # Pass TLA-Library so models in formal/tla/<domain>/ can EXTENDS tables in formal/tla/generated/
        java_lib_prefix = []
        if len(tlc_cmd) >= 2 and Path(tlc_cmd[0]).name == "java":
            tlc_is_java = True
        else:
            tlc_is_java = False

        base_env = os.environ.copy()

        def run_tlc_cmd(spec: Path, cfg: Path, metadir: Path, capture: bool = False):
            tla_lib = f"{spec.parent}{os.pathsep}{gen_dir}"
            env = base_env.copy()
            if tlc_is_java:
                cmd = [tlc_cmd[0], f"-DTLA-Library={tla_lib}", *tlc_cmd[1:]]
            else:
                cmd = [*tlc_cmd]
                env["TLA_LIBRARY"] = tla_lib
            return subprocess.run(
                [*cmd, "-workers", workers, "-metadir", str(metadir), "-config", str(cfg), str(spec)],
                cwd=metadir,
                env=env,
                capture_output=capture,
                text=capture,
            )

        ran = 0
        for m in tla_manifest["model"]:
            if not match_item(m["domain"], m["name"]):
                continue
            spec = tla_dir / m["domain"] / f"{m['name']}.tla"
            cfg = tla_dir / m["domain"] / f"{m['name']}.cfg"
            metadir = tmp_path / f"meta_{ran}"
            metadir.mkdir()
            print(f"=== {m['domain']}/{m['name']}.tla ===")
            res = run_tlc_cmd(spec, cfg, metadir)
            if res.returncode != 0:
                return res.returncode
            ran += 1

        for p in tla_manifest["progress"]:
            if not match_item(p["domain"], p["model"]):
                continue
            spec = tla_dir / p["domain"] / f"{p['model']}.tla"
            cfg = tla_dir / p["domain"] / p["config"]
            metadir = tmp_path / f"meta_{ran}"
            metadir.mkdir()
            print(f"=== {p['domain']}/{p['config']} ===")
            res = run_tlc_cmd(spec, cfg, metadir)
            if res.returncode != 0:
                return res.returncode
            ran += 1

        for c in tla_manifest["counterexample"]:
            if not match_item(c["domain"], c["model"]):
                continue
            spec = tla_dir / c["domain"] / f"{c['model']}.tla"
            cfg = tla_dir / c["domain"] / f"{c['model']}{c['suffix']}.cfg"
            metadir = tmp_path / f"meta_{ran}"
            metadir.mkdir()
            res = run_tlc_cmd(spec, cfg, metadir, capture=True)
            log = res.stdout + res.stderr
            if res.returncode == 0 or not re.search(c["expected"], log):
                sys.stderr.write(log)
                print(
                    f"formal/prove(tla): expected counterexample not observed for "
                    f"{c['domain']}/{c['model']}{c['suffix']}.cfg",
                    file=sys.stderr,
                )
                return 1
            if c["model"] == "ResourceLifetime" and not (
                re.search(r"<StageInitializerUpload[ (]", log)
                and re.search(r"<DestroyResource[ (]", log)
                and re.search(r"<FreeResource[ (]", log)
            ):
                sys.stderr.write(log)
                print("formal/prove(tla): expected ResourceLifetime historical trace missing", file=sys.stderr)
                return 1
            print(f"=== {c['domain']}/{c['model']}{c['suffix']}.cfg (expected failure) PASS ===")
            ran += 1

    if ran == 0:
        print(
            f"formal/prove(tla): 0 configs checked "
            f"(domain={domain!r}, model={model_filter!r})",
            file=sys.stderr,
        )
        return 1
    print(f"formal/prove(tla): PASS ({ran} configs checked)")
    return 0


def run_tlaps(
    manifest: dict,
    *,
    domain: str | None,
    model_filter: str | None,
    inventory_only: bool,
    strict: bool,
    check_isabelle: bool,
) -> int:
    tla_dir = REPO_ROOT / manifest["meta"]["tla_dir"]
    tla_manifest = _load_toml(REPO_ROOT / manifest["meta"]["tla_manifest"])
    inv_errors = validate_tlaps_inventory(tla_dir, tla_manifest)
    if inv_errors:
        for err in inv_errors:
            print(f"formal/prove(tlaps): {err}", file=sys.stderr)
        return 1

    entries = tla_manifest.get("tlaps", [])

    def match_entry(entry: dict) -> bool:
        if domain and entry["domain"] != domain:
            return False
        if model_filter and entry["model"] != model_filter and entry["proof"] != model_filter:
            return False
        return True

    selected = [e for e in entries if match_entry(e)]
    if (domain or model_filter) and not selected:
        print(
            f"formal/prove(tlaps): filter matched 0 proof modules "
            f"(domain={domain!r}, model={model_filter!r})",
            file=sys.stderr,
        )
        return 1

    print(f"prove(tlaps): inventory PASS ({len(entries)} proof modules)")
    if inventory_only:
        return 0

    for entry in selected:
        proof_file = tla_dir / entry["domain"] / f"{entry['proof']}.tla"
        src_errors = _audit_tlaps_source(proof_file, entry.get("required_theorems", []))
        if src_errors:
            for err in src_errors:
                print(f"formal/prove(tlaps): {err}", file=sys.stderr)
            return 1

    tlapm = _find_tlapm()
    if tlapm is None:
        msg = "formal/prove(tlaps): tlapm toolchain not installed"
        if strict:
            print(f"{msg} (--strict: failing)", file=sys.stderr)
            return 1
        print(f"{msg}; skipping (exit 77)", file=sys.stderr)
        return 77

    threads = os.environ.get("DXMT9_TLAPS_THREADS", "4")
    timeout_s = int(os.environ.get("DXMT9_TLAPS_TIMEOUT", "180"))
    gen_dir = tla_dir / tla_manifest["generated"]["dir"]
    tlaps_env = os.environ.copy()
    tlaps_bin_dir = Path(tlapm).resolve().parents[1] / "lib/tlaps/bin"
    if tlaps_bin_dir.is_dir():
        tlaps_env["PATH"] = f"{tlaps_bin_dir}{os.pathsep}{tlaps_env.get('PATH', '')}"
    with tempfile.TemporaryDirectory(prefix="dxmt9_tlaps_") as tmp:
        tmp_path = Path(tmp)
        for idx, entry in enumerate(selected):
            proof_file = (tla_dir / entry["domain"] / f"{entry['proof']}.tla").resolve()
            spec_dir = proof_file.parent
            work_dir = tmp_path / f"proof_{idx}_{entry['proof']}"
            work_dir.mkdir()
            cmd = [
                tlapm,
                "--nofp",
                *(["-C"] if check_isabelle else []),
                "--threads",
                threads,
                "-I",
                str(spec_dir),
                "-I",
                str(gen_dir),
                str(proof_file),
            ]
            # tlapm 1.5.0 spawns z3/isabelle via `/bin/sh -c`, so isolate it in a
            # process group and always killpg() to prevent leaked backend children.
            proc = subprocess.Popen(
                cmd,
                cwd=work_dir,
                env=tlaps_env,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                start_new_session=True,
            )
            try:
                output, _ = proc.communicate(timeout=timeout_s)
                returncode = proc.returncode
            except subprocess.TimeoutExpired:
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except (ProcessLookupError, PermissionError):
                    pass
                output, _ = proc.communicate()
                sys.stderr.write(output)
                print(
                    f"formal/prove(tlaps): {entry['domain']}/{entry['proof']}.tla timed out "
                    f"after {timeout_s}s",
                    file=sys.stderr,
                )
                return 1
            finally:
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except (ProcessLookupError, PermissionError):
                    pass
            if returncode != 0:
                sys.stderr.write(output)
                print(
                    f"formal/prove(tlaps): {entry['domain']}/{entry['proof']}.tla failed "
                    f"(exit {returncode})",
                    file=sys.stderr,
                )
                return returncode
            if TLAPS_OMITTED_WARN_RE.search(output) or TLAPS_ERROR_RE.search(output):
                sys.stderr.write(output)
                print(
                    f"formal/prove(tlaps): omitted or error diagnostics in "
                    f"{entry['domain']}/{entry['proof']}.tla",
                    file=sys.stderr,
                )
                return 1
            file_marker = f'File "{proof_file}"'
            tail = output.split(file_marker)[-1] if file_marker in output else output
            matches = TLAPS_OBLIGATIONS_RE.findall(tail)
            if not matches:
                sys.stderr.write(output)
                print(
                    f"formal/prove(tlaps): missing obligation summary for "
                    f"{entry['domain']}/{entry['proof']}.tla",
                    file=sys.stderr,
                )
                return 1
            count = int(matches[-1])
            min_ob = int(entry.get("min_obligations", 1))
            if count < min_ob:
                sys.stderr.write(output)
                print(
                    f"formal/prove(tlaps): {entry['domain']}/{entry['proof']}.tla proved {count} "
                    f"obligations (< {min_ob})",
                    file=sys.stderr,
                )
                return 1
            if check_isabelle and "Proof checking done. No errors found." not in tail:
                sys.stderr.write(output)
                print(
                    f"formal/prove(tlaps): Isabelle confirmation missing for "
                    f"{entry['domain']}/{entry['proof']}.tla",
                    file=sys.stderr,
                )
                return 1
            isa_note = ", Isabelle checked" if check_isabelle else ""
            print(
                f"prove(tlaps): {entry['domain']}/{entry['proof']}.tla PASS "
                f"({count} obligations proved{isa_note})"
            )

    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--lean",
        nargs="?",
        const="all",
        choices=["rings", "formal", "semantics", "air_validator", "msl_validator", "d3dbc_validator", "tbdr_validator", "cross_validator", "d3d8", "all"],
        help="Run Lean 4 proof suite(s)",
    )
    parser.add_argument("--tla", action="store_true", help="Run TLA+ inventory/TLC checks")
    parser.add_argument("--tlaps", action="store_true", help="Run TLAPS unbounded inductive proofs")
    parser.add_argument(
        "--no-isabelle",
        action="store_true",
        help="Skip Isabelle/TLA+ proof checking (-C) when running TLAPS",
    )
    parser.add_argument("--domain", help="Restrict TLA+/TLAPS execution to one domain")
    parser.add_argument("--model", help="Restrict TLA+/TLAPS execution to one model name")
    parser.add_argument(
        "--inventory-only",
        action="store_true",
        help="Validate TLA+/TLAPS inventory without invoking TLC or tlapm",
    )
    parser.add_argument(
        "--check-runtime-isolation",
        action="store_true",
        help="Run R-VERIF-17.3 runtime/proof import and .rsp closure audit on selected Lean suite(s)",
    )
    parser.add_argument(
        "--strict",
        action="store_true",
        help="Fail instead of returning exit 77 when required toolchains are missing",
    )
    args = parser.parse_args(argv)
    strict = args.strict or os.environ.get("DXMT9_PROVE_STRICT", "") == "1"

    manifest = _load_toml(MANIFEST_PATH)
    do_lean = args.lean is not None
    do_tlaps = args.tlaps
    do_runtime_iso_only = args.check_runtime_isolation and (
        (not do_lean and not args.tla and not do_tlaps)
        or (do_lean and args.inventory_only and not args.tla and not do_tlaps)
    )
    do_tla = args.tla or (
        (not args.tlaps)
        and (not do_runtime_iso_only)
        and (args.inventory_only or args.domain is not None or args.model is not None)
    )
    if not do_lean and not do_tla and not do_tlaps and not do_runtime_iso_only:
        do_lean = True
        do_tla = True
        args.lean = "all"

    if do_runtime_iso_only:
        return run_runtime_isolation(manifest, [args.lean or "all"])

    if do_lean:
        rc = run_lean(
            manifest,
            [args.lean],
            strict=strict,
            check_runtime_isolation=args.check_runtime_isolation,
        )
        if rc != 0:
            return rc
    if do_tla:
        rc = run_tla(
            manifest,
            domain=args.domain,
            model_filter=args.model,
            inventory_only=args.inventory_only,
            strict=strict,
        )
        if rc != 0:
            return rc
    if do_tlaps:
        check_isabelle = (not args.no_isabelle) and os.environ.get("DXMT9_TLAPS_CHECK_ISABELLE", "1") != "0"
        rc = run_tlaps(
            manifest,
            domain=args.domain,
            model_filter=args.model,
            inventory_only=args.inventory_only,
            strict=strict,
            check_isabelle=check_isabelle,
        )
        if rc != 0:
            return rc
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
