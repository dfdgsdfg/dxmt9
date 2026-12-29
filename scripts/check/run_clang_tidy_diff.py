#!/usr/bin/env python3
"""Run clang-tidy on changed or specified C, C++, and Objective-C++ files."""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
TIDY_EXTS = {".c", ".cpp", ".mm"}
HEADERS = {".h", ".hpp", ".inl", ".inc"}
MOVE_CHECK = "bugprone-use-after-move"
# Homebrew LLVM can diagnose extra compiler warnings compared to Apple Clang.
# Keep the build's -Werror policy in Meson and promote only the requested tidy check here.
MOVE_OPTIONS = ["--extra-arg=-Wno-error", f"--checks=-*,{MOVE_CHECK}",
                f"--warnings-as-errors={MOVE_CHECK}"]


def is_pe_x86_only(rel: str) -> bool:
    return rel.startswith("src/d3d8/") and Path(rel).suffix in {".c", ".cpp"}


def is_pe_only(rel: str) -> bool:
    if rel.startswith("src/d3d9/pe/") and rel.endswith(".cpp"):
        return True
    if rel.startswith("src/win32/") and rel.endswith(".cpp"):
        return True
    if (
        rel.startswith("src/winemetal/")
        and not rel.startswith("src/winemetal/unix/")
        and Path(rel).suffix in {".c", ".cpp"}
    ):
        return True
    return False


def find_darwin_clang_tidy() -> str | None:
    env_tool = os.environ.get("DXMT9_CLANG_TIDY")
    if env_tool and os.access(env_tool, os.X_OK):
        return env_tool
    for candidate in (
        "/opt/homebrew/opt/llvm/bin/clang-tidy",
        "/opt/homebrew/opt/llvm@23/bin/clang-tidy",
    ):
        if os.access(candidate, os.X_OK):
            return candidate
    return shutil.which("clang-tidy")


def find_mingw_clang_tidy() -> tuple[str | None, Path | None]:
    env_tool = os.environ.get("DXMT9_MINGW_CLANG_TIDY")
    if env_tool and os.access(env_tool, os.X_OK):
        tool_path = Path(env_tool).resolve()
        return str(tool_path), tool_path.parent.parent

    roots: list[Path] = []
    if os.environ.get("LLVM_MINGW_ROOT"):
        roots.append(Path(os.environ["LLVM_MINGW_ROOT"]))
    roots.append(Path.home() / "opt" / "llvm-mingw")
    roots.append(Path.home() / "llvm-mingw")
    roots.append(Path("/opt/llvm-mingw"))
    for root in roots:
        candidate = root / "bin" / "clang-tidy"
        if os.access(candidate, os.X_OK):
            return str(candidate), root
    return None, None


def load_compile_db_files(build_dir: Path) -> set[Path]:
    db_path = build_dir / "compile_commands.json"
    if not db_path.exists():
        return set()
    entries = json.loads(db_path.read_text(encoding="utf-8"))
    files: set[Path] = set()
    for entry in entries:
        raw_file = entry.get("file")
        raw_dir = entry.get("directory")
        if not raw_file:
            continue
        file_path = Path(raw_file)
        if not file_path.is_absolute() and raw_dir:
            file_path = Path(raw_dir) / file_path
        files.add(file_path.resolve())
    return files


def collect_changed_files(base: str) -> list[str]:
    result = subprocess.run(
        ["git", "diff", "--name-only", "--diff-filter=ACMR", base, "--"],
        cwd=REPO_ROOT,
        text=True,
        capture_output=True,
        check=True,
    )
    paths = [line.strip() for line in result.stdout.splitlines() if line.strip()]
    if base == "HEAD":
        untracked = subprocess.run(
            ["git", "ls-files", "--others", "--exclude-standard"],
            cwd=REPO_ROOT,
            text=True,
            capture_output=True,
            check=True,
        )
        paths.extend(
            line.strip() for line in untracked.stdout.splitlines() if line.strip()
        )
    seen: set[str] = set()
    filtered: list[str] = []
    for rel in paths:
        if rel in seen:
            continue
        seen.add(rel)
        if Path(rel).suffix in TIDY_EXTS | HEADERS and (REPO_ROOT / rel).is_file():
            filtered.append(rel)
    return filtered


def header_users(build: Path, headers: set[str]) -> dict[str, set[str]]:
    """Use the compiler's transitive dependencies, including generated includes."""
    if not headers or not (build / ".ninja_deps").is_file():
        return {}
    entries = json.loads((build / "compile_commands.json").read_text())
    sources = {}
    for entry in entries:
        source = (Path(entry["directory"]) / entry["file"]).resolve()
        if source.is_relative_to(REPO_ROOT) and source.suffix in TIDY_EXTS:
            sources[entry["output"]] = str(source.relative_to(REPO_ROOT))
    wanted = {os.path.relpath(REPO_ROOT / h, build): h for h in headers}
    wanted.update({str(REPO_ROOT / h): h for h in headers})
    deps = subprocess.check_output(["ninja", "-t", "deps"], cwd=build, text=True)
    users: dict[str, set[str]] = {}
    source = None
    for line in deps.splitlines():
        if ": #deps " in line:
            source = sources.get(line.split(": #deps ", 1)[0])
        elif source and (header := wanted.get(line.strip())):
            users.setdefault(header, set()).add(source)
    return users


def diagnostic_options(build: Path, candidates: list[str], args: argparse.Namespace) -> list[str]:
    # Clang can report the same header relative to the build or the checkout.
    names = set(candidates)
    names.update(os.path.relpath(REPO_ROOT / path, build) for path in candidates)
    headers = sorted(p for p in names if Path(p).suffix in HEADERS)
    options = []
    if headers:
        paths = "|".join(re.escape(h) for h in headers)
        options.append(f"--header-filter=(^|/)({paths})$")
    if args.use_after_move:
        options.extend(MOVE_OPTIONS)
        options.append("--line-filter=" + json.dumps([{"name": p} for p in sorted(names)]))
    elif args.warnings_as_errors:
        options.append("--warnings-as-errors=*")
    return options


def run_tidy(cmd: list[str], dry_run: bool) -> int:
    if dry_run:
        print("+", " ".join(cmd))
        return 0
    proc = subprocess.run(cmd, cwd=REPO_ROOT, check=False)
    return proc.returncode


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Run clang-tidy across changed or specified dxmt9 sources."
    )
    parser.add_argument(
        "--base",
        default="HEAD",
        help="Git diff base ref when --files is omitted (default: HEAD).",
    )
    parser.add_argument(
        "--files",
        nargs="*",
        help="Explicit C/C++/ObjC++ source paths relative to repo root.",
    )
    parser.add_argument(
        "--darwin-build",
        default="build",
        help="Darwin Meson build directory (default: build).",
    )
    parser.add_argument(
        "--pe-build",
        default="build-win32-x64-builtin",
        help="Windows PE Meson build directory (default: build-win32-x64-builtin).",
    )
    parser.add_argument(
        "--pe-x86-build",
        default=None,
        help="Optional 32-bit Windows PE Meson build directory for x86-only sources (e.g. build-win32-x86).",
    )
    parser.add_argument(
        "--use-after-move",
        action="store_true",
        help="Run only bugprone-use-after-move, fail on diagnostics and uncovered runtime files.",
    )
    parser.add_argument(
        "--warnings-as-errors",
        action="store_true",
        help="Fail when clang-tidy emits any warning.",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="Print resolved clang-tidy commands without running them.",
    )
    args = parser.parse_args()

    candidates = (
        [p for p in args.files if Path(p).suffix in TIDY_EXTS | HEADERS]
        if args.files is not None
        else collect_changed_files(args.base)
    )
    if not candidates:
        print("clang-tidy diff: no matching C/C++/ObjC++ files to check.")
        return 0

    darwin_dir = (REPO_ROOT / args.darwin_build).resolve()
    pe_dir = (REPO_ROOT / args.pe_build).resolve()
    pe_x86_dir = (REPO_ROOT / args.pe_x86_build).resolve() if args.pe_x86_build else None
    darwin_db = load_compile_db_files(darwin_dir)
    pe_db = load_compile_db_files(pe_dir)
    pe_x86_db = load_compile_db_files(pe_x86_dir) if pe_x86_dir else set()

    headers = {p for p in candidates if Path(p).suffix in HEADERS}
    native_users = header_users(darwin_dir, headers)
    pe_users = header_users(pe_dir, headers)
    pe_x86_users = header_users(pe_x86_dir, headers) if pe_x86_dir else {}
    missing = headers - native_users.keys() - pe_users.keys() - pe_x86_users.keys()
    darwin_files = sorted(set().union(*native_users.values()))
    pe_files = sorted(set().union(*pe_users.values()))
    pe_x86_files = sorted(set().union(*pe_x86_users.values()))
    for rel in candidates:
        if rel in headers:
            continue
        abs_path = (REPO_ROOT / rel).resolve()
        if pe_x86_dir and is_pe_x86_only(rel):
            if abs_path in pe_x86_db:
                pe_x86_files.append(rel)
            else:
                missing.add(rel)
        elif is_pe_only(rel):
            if abs_path in pe_db:
                pe_files.append(rel)
            else:
                missing.add(rel)
        else:
            if abs_path in darwin_db:
                darwin_files.append(rel)
            elif abs_path in pe_db:
                pe_files.append(rel)
            elif pe_x86_dir and abs_path in pe_x86_db:
                pe_x86_files.append(rel)
            else:
                missing.add(rel)

    for rel in sorted(missing):
        print(f"clang-tidy diff: no built translation unit for {rel}", file=sys.stderr)
    if args.use_after_move and any(p.startswith(("src/", "include/")) for p in missing):
        return 1
    darwin_files = sorted(set(darwin_files))
    pe_files = sorted(set(pe_files))
    pe_x86_files = sorted(set(pe_x86_files))

    exit_code = 0
    if darwin_files:
        darwin_tool = find_darwin_clang_tidy()
        if not darwin_tool:
            print(
                "clang-tidy diff: Darwin clang-tidy not found (install llvm or set DXMT9_CLANG_TIDY)",
                file=sys.stderr,
            )
            return 1
        cmd = [darwin_tool, "-p", str(darwin_dir)]
        cmd.extend(diagnostic_options(darwin_dir, candidates, args))
        with ThreadPoolExecutor(max_workers=3) as workers:
            results = workers.map(lambda rel: run_tidy([*cmd, rel], args.dry_run), darwin_files)
            for rc in results:
                if rc != 0:
                    exit_code = rc

    if pe_files or pe_x86_files:
        mingw_tool, mingw_root = find_mingw_clang_tidy()
        if not mingw_tool or not mingw_root:
            print(
                "clang-tidy diff: llvm-mingw clang-tidy not found (set DXMT9_MINGW_CLANG_TIDY or LLVM_MINGW_ROOT)",
                file=sys.stderr,
            )
            return 1
        if pe_files:
            sysroot = mingw_root / "x86_64-w64-mingw32"
            options = diagnostic_options(pe_dir, candidates, args)
            for rel in pe_files:
                cmd = [
                    mingw_tool,
                    "-p",
                    str(pe_dir),
                    "--extra-arg-before=--target=x86_64-w64-mingw32",
                    f"--extra-arg-before=--sysroot={sysroot}",
                ]
                if Path(rel).suffix == ".cpp":
                    cmd.append("--extra-arg=-stdlib=libc++")
                cmd.extend(options)
                cmd.append(rel)
                rc = run_tidy(cmd, args.dry_run)
                if rc != 0:
                    exit_code = rc
        if pe_x86_files and pe_x86_dir is not None:
            sysroot = mingw_root / "i686-w64-mingw32"
            options = diagnostic_options(pe_x86_dir, candidates, args)
            for rel in pe_x86_files:
                cmd = [
                    mingw_tool,
                    "-p",
                    str(pe_x86_dir),
                    "--extra-arg-before=--target=i686-w64-mingw32",
                    f"--extra-arg-before=--sysroot={sysroot}",
                ]
                if Path(rel).suffix == ".cpp":
                    cmd.append("--extra-arg=-stdlib=libc++")
                cmd.extend(options)
                cmd.append(rel)
                rc = run_tidy(cmd, args.dry_run)
                if rc != 0:
                    exit_code = rc

    return exit_code


if __name__ == "__main__":
    raise SystemExit(main())
