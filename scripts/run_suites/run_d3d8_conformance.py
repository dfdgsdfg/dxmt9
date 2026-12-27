#!/usr/bin/env python3
"""Chunked Wine runner for the 32-bit x86 PE D3D8 conformance suite."""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from scripts.wine.resolve import load_manifest  # noqa: E402

DEFAULT_EXE = REPO_ROOT / "build-win32-x86-builtin/tests/conformance/d3d8/dxmt9-d3d8-conformance.exe"
DEFAULT_MANIFEST = REPO_ROOT / "tests/conformance/d3d8/MANIFEST.toml"
DEFAULT_WINE_MANIFEST = REPO_ROOT / "experiments/wine/manifest.toml"
DEFAULT_OUTPUT = REPO_ROOT / "tmp/d3d8-conformance-results.json"

RUN_RE = re.compile(r"^RUN\s+\[(\d+):([^\]]+)\]\s*$")
RESULT_RE = re.compile(r"^(PASS|FAIL|SKIP)\s+\[([^\]]+)\](?:\s+.*)?$")


def parse_args() -> argparse.Namespace:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--mode", choices=("wined3d", "dxmt9"), default="wined3d")
    p.add_argument("--wine-id", default="hadron-0.4.1")
    p.add_argument("--wine-manifest", type=Path, default=DEFAULT_WINE_MANIFEST)
    p.add_argument("--exe", type=Path, default=DEFAULT_EXE)
    p.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    p.add_argument("--prefix", type=Path, default=None)
    p.add_argument("--chunk-size", type=int, default=4)
    p.add_argument("--timeout", type=float, default=60.0)
    p.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    p.add_argument("--no-archive", action="store_true")
    return p.parse_args()


def main() -> int:
    args = parse_args()
    if not args.exe.is_file():
        print(f"error: missing conformance exe: {args.exe}", file=sys.stderr)
        return 2
    manifest_data = tomllib.loads(args.manifest.read_text(encoding="utf-8"))
    total_cases = len(manifest_data.get("case", []))
    wine_manifest = load_manifest(args.wine_manifest)
    entry = next((e for e in wine_manifest if e.id == args.wine_id), None)
    if entry is None:
        print(f"error: unknown wine-id '{args.wine_id}'", file=sys.stderr)
        return 2
    wine_bin = entry.wine_bin()
    if wine_bin is None or not wine_bin.is_file():
        print(f"error: missing wine binary for '{args.wine_id}': {wine_bin}", file=sys.stderr)
        return 2

    temp_pfx: tempfile.TemporaryDirectory[str] | None = None
    if args.prefix is not None:
        prefix = args.prefix
        prefix.mkdir(parents=True, exist_ok=True)
    else:
        temp_pfx = tempfile.TemporaryDirectory(prefix="dxmt9-d3d8-conf-")
        prefix = Path(temp_pfx.name)

    env = entry.runtime_env(os.environ.copy())
    env["WINEPREFIX"] = str(prefix)
    env["WINEDEBUG"] = env.get("WINEDEBUG", "-all")
    env["WINEESYNC"] = "0"
    if args.mode == "wined3d":
        env["WINEDLLOVERRIDES"] = "d3d8=b;d3d9=b;mscoree,mshtml,winemenubuilder.exe="
    else:
        env["DXMT9_WINE_METAL_SURFACE_PROTOCOL"] = entry.metal_surface_protocol
        env["DXMT9_WINE_MANIFEST_ID"] = entry.id
        env["WINEDLLOVERRIDES"] = "d3d8=n;d3d9=b;winemetal_dxmt9=b;mscoree,mshtml,winemenubuilder.exe="

    results: dict[str, str] = {}
    with tempfile.TemporaryDirectory(prefix="dxmt9-d3d8-run-") as run_dir:
        staged_exe = Path(run_dir) / args.exe.name
        shutil.copy2(args.exe, staged_exe)
        if args.mode == "dxmt9":
            pe_x86 = REPO_ROOT / "build-win32-x86-builtin"
            for rel in (
                "src/d3d8/d3d8.dll",
                "tests/conformance/d3d9/libc++.dll",
                "tests/conformance/d3d9/libunwind.dll",
            ):
                src = pe_x86 / rel
                if not src.is_file():
                    print(f"error: dxmt9 mode requires built DLL: {src}", file=sys.stderr)
                    return 2
                dst = Path(run_dir) / src.name
                shutil.copy2(src, dst)
                # Clear the 32-byte Wine builtin marker (0x40..0x60) on the temp d3d8.dll
                # copy so Wine loads it cleanly under d3d8=n without touching build outputs.
                if src.name == "d3d8.dll":
                    data = bytearray(dst.read_bytes())
                    if len(data) >= 0x60 and data[0x40:0x50] == b"Wine builtin DLL":
                        data[0x40:0x60] = b"\x00" * 32
                        dst.write_bytes(data)

            unix_arch = "aarch64-unix" if entry.host_arch == "arm64" else "x86_64-unix"
            unix_build_dir = "build-arm64-builtin" if entry.host_arch == "arm64" else "build-x86_64-builtin"
            winedll_root = Path(run_dir) / "winedll"
            pe_builtin_dir = winedll_root / "i386-windows"
            unix_builtin_dir = winedll_root / unix_arch
            pe_builtin_dir.mkdir(parents=True, exist_ok=True)
            unix_builtin_dir.mkdir(parents=True, exist_ok=True)

            for rel in ("src/win32/d3d9.dll", "src/winemetal/winemetal_dxmt9.dll"):
                src = pe_x86 / rel
                if not src.is_file():
                    print(f"error: dxmt9 mode requires builtin DLL: {src}", file=sys.stderr)
                    return 2
                shutil.copy2(src, pe_builtin_dir / src.name)

            unix_so = REPO_ROOT / unix_build_dir / "src/winemetal/unix/winemetal_dxmt9.so"
            if not unix_so.is_file():
                print(f"error: dxmt9 mode requires built unixlib: {unix_so}", file=sys.stderr)
                return 2
            staged_so = unix_builtin_dir / unix_so.name
            shutil.copy2(unix_so, staged_so)
            existing_dllpath = env.get("WINEDLLPATH", "")
            env["WINEDLLPATH"] = (
                f"{winedll_root}{os.pathsep}{existing_dllpath}" if existing_dllpath else str(winedll_root)
            )
            env["DXMT9_WINEMETAL_SO"] = str(staged_so.resolve())

        start = 0
        while start < total_cases:
            end = min(start + max(1, args.chunk_size), total_cases)
            try:
                proc = subprocess.run(
                    [str(wine_bin), str(staged_exe), f"start={start}", f"end={end}"],
                    cwd=run_dir,
                    env=env,
                    capture_output=True,
                    text=True,
                    timeout=args.timeout,
                )
                output = proc.stdout + ("\n" + proc.stderr if proc.stderr else "")
            except subprocess.TimeoutExpired as exc:
                output = (exc.stdout or "") if isinstance(exc.stdout, str) else ""
                print(f"TIMEOUT chunk {start}..{end}", file=sys.stderr)
            active_name: str | None = None
            for line in output.splitlines():
                line_s = line.strip()
                m_run = RUN_RE.match(line_s)
                if m_run:
                    active_name = m_run.group(2)
                    continue
                m_res = RESULT_RE.match(line_s)
                if m_res:
                    results[m_res.group(2)] = m_res.group(1).lower()
                    active_name = None
                elif line_s.startswith("FAIL "):
                    print(line_s, flush=True)
            if active_name is not None and active_name not in results:
                results[active_name] = "timeout"
            start = end

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")

    passed = sum(1 for v in results.values() if v == "pass")
    failed = sum(1 for v in results.values() if v == "fail")
    skipped = sum(1 for v in results.values() if v == "skip")
    timed_out = sum(1 for v in results.values() if v == "timeout")
    print(f"d3d8-conformance ({args.mode}): pass={passed} fail={failed} skip={skipped} timeout={timed_out} total={total_cases}")
    for name, status in results.items():
        if status != "pass":
            print(f"  {status.upper()}: {name}")

    if temp_pfx is not None:
        temp_pfx.cleanup()
    return 0 if (failed == 0 and timed_out == 0 and len(results) == total_cases) else 1


if __name__ == "__main__":
    raise SystemExit(main())
