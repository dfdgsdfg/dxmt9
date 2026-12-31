#!/usr/bin/env python3
"""Unified generator / drift-checker for formal/ (R-VERIF-41.3).

Drives both:
  - Lean 4 -> C++23 constexpr reflection headers (`src/*/generated/*.generated.hpp`)
  - Transitional C++ -> TLA+ helper tables (`formal/tla/generated/*.tla`)

Reads target inventories from `formal/MANIFEST.toml`.
"""

from __future__ import annotations

import argparse
import difflib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import tomllib


REPO_ROOT = Path(__file__).resolve().parents[2]
MANIFEST_PATH = REPO_ROOT / "formal/MANIFEST.toml"


def _find_lake() -> str | None:
    lake = shutil.which("lake")
    if lake:
        return lake
    elan_lake = Path.home() / ".elan" / "bin" / "lake"
    if elan_lake.is_file() and os.access(elan_lake, os.X_OK):
        return str(elan_lake)
    return None


def _load_manifest() -> dict:
    return tomllib.loads(MANIFEST_PATH.read_text(encoding="utf-8"))


def _parse_only_keys(raw_only: list[str] | None) -> list[str]:
    if not raw_only:
        return []
    keys: list[str] = []
    seen: set[str] = set()
    for item in raw_only:
        for part in item.split(","):
            key = part.strip()
            if key and key not in seen:
                seen.add(key)
                keys.append(key)
    return keys


def select_generated_headers(
    manifest: dict, only_keys: list[str] | None = None
) -> tuple[list[dict], list[str]]:
    headers = manifest.get("generated_header", [])
    if not only_keys:
        return headers, []
    known = {entry["key"] for entry in headers}
    unknown = [key for key in only_keys if key not in known]
    if unknown:
        return [], unknown
    selected_set = set(only_keys)
    return [entry for entry in headers if entry["key"] in selected_set], []


def run_lean_codegen(
    manifest: dict,
    *,
    write: bool,
    strict: bool,
    only_keys: list[str] | None = None,
) -> int:
    all_headers = manifest.get("generated_header", [])
    if not all_headers:
        print("formal/generator: no generated_header entries in formal/MANIFEST.toml", file=sys.stderr)
        return 1

    headers, unknown_keys = select_generated_headers(manifest, only_keys)
    if unknown_keys:
        valid_keys = ", ".join(entry["key"] for entry in all_headers)
        print(
            f"formal/generator: unknown --only header key(s): {', '.join(unknown_keys)} "
            f"(valid keys: {valid_keys})",
            file=sys.stderr,
        )
        return 2

    lake = _find_lake()
    if lake is None:
        msg = "formal/generator: lake/lean4 toolchain not installed"
        if strict:
            print(f"{msg} (--strict: failing)", file=sys.stderr)
            return 1
        print(f"{msg}; skipping (exit 77)", file=sys.stderr)
        return 77

    lean_dir = REPO_ROOT / manifest["meta"]["lean_dir"]

    env = os.environ.copy()
    lake_parent = str(Path(lake).parent)
    if lake_parent not in env.get("PATH", "").split(os.pathsep):
        env["PATH"] = f"{lake_parent}{os.pathsep}{env.get('PATH', '')}"

    build = subprocess.run(
        [lake, "build", "dxmt9-semantics-codegen"],
        cwd=lean_dir,
        env=env,
        capture_output=True,
        text=True,
    )
    if build.returncode != 0:
        sys.stderr.write(build.stdout)
        sys.stderr.write(build.stderr)
        return build.returncode

    codegen_bin = lean_dir / ".lake/build/bin/dxmt9-semantics-codegen"
    if not codegen_bin.is_file():
        print(f"formal/generator: missing codegen binary: {codegen_bin}", file=sys.stderr)
        return 1

    if write:
        for entry in headers:
            key = entry["key"]
            rel = entry["target"]
            out_path = REPO_ROOT / rel
            out_path.parent.mkdir(parents=True, exist_ok=True)
            res = subprocess.run([str(codegen_bin), key], capture_output=True, text=True)
            if res.returncode != 0:
                sys.stderr.write(res.stderr)
                return res.returncode
            with tempfile.NamedTemporaryFile(
                "w", encoding="utf-8", delete=False, dir=out_path.parent, suffix=".tmp"
            ) as tmp:
                tmp.write(res.stdout)
                tmp_path = Path(tmp.name)
            tmp_path.replace(out_path)
            print(f"generated: {rel}")
        return 0

    drifted = False
    for entry in headers:
        key = entry["key"]
        rel = entry["target"]
        out_path = REPO_ROOT / rel
        res = subprocess.run([str(codegen_bin), key], capture_output=True, text=True)
        if res.returncode != 0:
            sys.stderr.write(res.stderr)
            return res.returncode
        if not out_path.is_file():
            print(f"formal/generator: missing generated header: {rel}", file=sys.stderr)
            drifted = True
            continue
        actual = out_path.read_text(encoding="utf-8")
        if actual != res.stdout:
            diff = difflib.unified_diff(
                actual.splitlines(keepends=True),
                res.stdout.splitlines(keepends=True),
                fromfile=rel,
                tofile=f"expected:{key}",
            )
            sys.stderr.writelines(diff)
            print(f"formal/generator: DRIFT detected in {rel}", file=sys.stderr)
            drifted = True

    if drifted:
        only_hint = f" --only {','.join(only_keys)}" if only_keys else ""
        print(
            f"Run: bash scripts/run_python.sh formal/generator/generate.py --write --lean{only_hint}",
            file=sys.stderr,
        )
        return 1

    print(f"formal/generator(lean): zero drift across {len(headers)} generated headers")
    return 0


def run_tla_generators(manifest: dict, *, write: bool) -> int:
    tables = manifest.get("tla_generated_table", [])
    seen_generators: list[str] = []
    for entry in tables:
        gen = entry["generator"]
        if gen not in seen_generators:
            seen_generators.append(gen)

    py = REPO_ROOT / "scripts/run_python.sh"
    for gen in seen_generators:
        cmd = ["bash", str(py), str(REPO_ROOT / gen)]
        if not write:
            cmd.append("--check")
        res = subprocess.run(cmd, cwd=REPO_ROOT)
        if res.returncode != 0:
            return res.returncode

    if not write:
        extra_seen: set[tuple[str, ...]] = set()
        for entry in tables:
            for extra in entry.get("extra_checks", []):
                args = (entry["generator"], extra)
                if args in extra_seen:
                    continue
                extra_seen.add(args)
                cmd = ["bash", str(py), str(REPO_ROOT / entry["generator"]), extra]
                res = subprocess.run(cmd, cwd=REPO_ROOT)
                if res.returncode != 0:
                    return res.returncode

    mode = "generated" if write else "zero drift across"
    print(f"formal/generator(tla): {mode} {len(tables)} TLA helper tables")
    return 0


def run_api_constants_generator(manifest: dict, *, write: bool) -> int:
    entries = manifest.get("api_constants_generated", [])
    if not entries:
        return 0
    seen_generators: list[str] = []
    for entry in entries:
        gen = entry["generator"]
        if gen not in seen_generators:
            seen_generators.append(gen)
    py = REPO_ROOT / "scripts/run_python.sh"
    for gen in seen_generators:
        cmd = ["bash", str(py), str(REPO_ROOT / gen), "--write" if write else "--check"]
        res = subprocess.run(cmd, cwd=REPO_ROOT)
        if res.returncode != 0:
            return res.returncode
    mode = "generated" if write else "zero drift across"
    print(f"formal/generator(constants): {mode} {len(entries)} API constant outputs")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="Verify zero drift (default)")
    mode.add_argument("--write", action="store_true", help="Regenerate outputs in place")

    scope = parser.add_mutually_exclusive_group()
    scope.add_argument("--all", action="store_true", help="Run constants, Lean, and TLA generators (default)")
    scope.add_argument("--constants", action="store_true", help="Run API constants generator only")
    scope.add_argument("--lean", action="store_true", help="Run Lean->C++ constexpr generators only")
    scope.add_argument("--tla", action="store_true", help="Run C++->TLA+ table generators only")

    parser.add_argument(
        "--only",
        action="append",
        default=None,
        metavar="KEY[,KEY...]",
        help="Restrict Lean header codegen/drift-check to selected generated_header key(s) (comma-separated or repeatable)",
    )
    parser.add_argument(
        "--strict",
        action="store_true",
        help="Fail instead of returning exit 77 when Lean toolchain is missing",
    )
    args = parser.parse_args(argv)

    write = bool(args.write)
    explicit_scope = args.constants or args.lean or args.tla
    do_constants = args.constants or args.all or not explicit_scope
    do_lean = args.lean or args.all or not explicit_scope
    do_tla = args.tla or args.all or not explicit_scope

    only_keys: list[str] | None = None
    if args.only is not None:
        only_keys = _parse_only_keys(args.only)
        if not only_keys:
            print("formal/generator: --only requires at least one non-empty header key", file=sys.stderr)
            return 2
        if not do_lean:
            print(
                "formal/generator: --only requires Lean codegen scope (--lean or --all)",
                file=sys.stderr,
            )
            return 2

    manifest = _load_manifest()
    if only_keys is not None:
        all_headers = manifest.get("generated_header", [])
        _, unknown_keys = select_generated_headers(manifest, only_keys)
        if unknown_keys:
            valid_keys = ", ".join(entry["key"] for entry in all_headers)
            print(
                f"formal/generator: unknown --only header key(s): {', '.join(unknown_keys)} "
                f"(valid keys: {valid_keys})",
                file=sys.stderr,
            )
            return 2

    if do_constants:
        rc = run_api_constants_generator(manifest, write=write)
        if rc != 0:
            return rc
    if do_tla:
        rc = run_tla_generators(manifest, write=write)
        if rc != 0:
            return rc
    if do_lean:
        rc = run_lean_codegen(manifest, write=write, strict=args.strict, only_keys=only_keys)
        if rc != 0:
            return rc
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
