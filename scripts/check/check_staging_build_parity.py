#!/usr/bin/env python3
"""Verify DXMT9_VERSION_STR and kBridgeAbiHash parity across staging build dirs."""
from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_STAGING_DIRS = (
    "build",
    "build-x86_64-builtin",
    "build-win32-x64-builtin",
    "build-win32-x86-builtin",
)

VERSION_RE = re.compile(r'#define\s+DXMT9_VERSION_STR\s+"([^"]+)"')
ABI_HASH_RE = re.compile(r"kBridgeAbiHash\s*=\s*(0x[0-9a-fA-F]+)ULL")


def git_head_short(repo_root: Path) -> str | None:
    try:
        out = subprocess.check_output(
            ["git", "-C", str(repo_root), "rev-parse", "--short", "HEAD"],
            text=True,
            stderr=subprocess.DEVNULL,
        ).strip()
        return out or None
    except Exception:
        return None


def inspect_build_dir(build_dir: Path) -> dict[str, str | None]:
    version_path = build_dir / "dxmt9_version.generated.h"
    abi_path = build_dir / "dxmt9_bridge_ops.generated.h"
    version: str | None = None
    abi_hash: str | None = None
    if version_path.is_file():
        m = VERSION_RE.search(version_path.read_text(encoding="utf-8", errors="replace"))
        if m:
            version = m.group(1)
    if abi_path.is_file():
        m = ABI_HASH_RE.search(abi_path.read_text(encoding="utf-8", errors="replace"))
        if m:
            abi_hash = m.group(1).lower()
    return {
        "dir": str(build_dir),
        "version": version,
        "abi_hash": abi_hash,
    }


def check_parity(
    dirs: list[Path],
    require_head: bool = False,
    repo_root: Path = REPO_ROOT,
) -> tuple[bool, dict]:
    records = [inspect_build_dir(d) for d in dirs]
    errors: list[str] = []

    present_versions = {r["dir"]: r["version"] for r in records if r["version"] is not None}
    missing_versions = [r["dir"] for r in records if r["version"] is None]
    if missing_versions:
        errors.append(
            "missing dxmt9_version.generated.h / DXMT9_VERSION_STR in: "
            + ", ".join(missing_versions)
        )
    if len(set(present_versions.values())) > 1:
        detail = ", ".join(f"{d}={v}" for d, v in present_versions.items())
        errors.append(f"DXMT9_VERSION_STR mismatch across staging dirs: {detail}")

    present_abis = {r["dir"]: r["abi_hash"] for r in records if r["abi_hash"] is not None}
    if len(set(present_abis.values())) > 1:
        detail = ", ".join(f"{d}={h}" for d, h in present_abis.items())
        errors.append(f"kBridgeAbiHash mismatch across staging dirs: {detail}")

    head_sha = git_head_short(repo_root) if require_head else None
    if require_head:
        if not head_sha:
            errors.append("failed to resolve git HEAD short SHA for --require-head")
        else:
            for d, ver in present_versions.items():
                if head_sha not in ver:
                    errors.append(
                        f"staging dir {d} ({ver}) does not match git HEAD {head_sha}"
                    )

    payload = {
        "ok": not errors,
        "head": head_sha,
        "dirs": records,
        "errors": errors,
    }
    return not errors, payload


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--dirs",
        nargs="+",
        type=Path,
        default=None,
        help="Staging build directories to inspect (defaults to existing standard dirs).",
    )
    parser.add_argument(
        "--require-head",
        action="store_true",
        help="Require every inspected DXMT9_VERSION_STR to include current git short HEAD.",
    )
    parser.add_argument("--json", action="store_true", help="Emit JSON output.")
    args = parser.parse_args()

    if args.dirs is not None:
        dirs = args.dirs
    else:
        dirs = [REPO_ROOT / name for name in DEFAULT_STAGING_DIRS if (REPO_ROOT / name).is_dir()]
    if not dirs:
        print("FAIL: no staging build directories found", file=sys.stderr)
        return 1

    ok, payload = check_parity(dirs, require_head=args.require_head)
    if args.json:
        print(json.dumps(payload, indent=2))
    elif ok:
        summary = ", ".join(
            f"{Path(r['dir']).name}={r['version']}(abi={r['abi_hash'] or 'n/a'})"
            for r in payload["dirs"]
        )
        print(f"staging build parity OK: {summary}")
    else:
        for err in payload["errors"]:
            print(f"FAIL: {err}", file=sys.stderr)
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
