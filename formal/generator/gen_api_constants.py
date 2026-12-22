#!/usr/bin/env python3
"""Generate Lean 4, C++23, and PE SDK static_assert files from d3d9_api_constants.toml."""

from __future__ import annotations

import argparse
import difflib
from pathlib import Path
import sys
import tempfile
import tomllib


REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_SPEC = REPO_ROOT / "formal/specs/d3d9_api_constants.toml"
OUT_LEAN = REPO_ROOT / "formal/lean/Dxmt9Semantics/ApiConstants.lean"
OUT_HPP = REPO_ROOT / "include/dxmt9/generated/dxmt9_api_constants.generated.hpp"
OUT_PE_INC = REPO_ROOT / "src/d3d9/pe/generated/d3d9_pe_sdk_constants_assert.generated.inc"


def load_constants(spec_path: Path) -> list[dict]:
    data = tomllib.loads(spec_path.read_text(encoding="utf-8"))
    items = data.get("constant", [])
    if not items:
        raise ValueError(f"no [[constant]] entries in {spec_path}")
    seen: set[str] = set()
    for entry in items:
        name = entry["name"]
        if name in seen:
            raise ValueError(f"duplicate constant name: {name}")
        seen.add(name)
        val = entry["value"]
        ctype = entry.get("type", "u32")
        if ctype == "u32":
            if not isinstance(val, int) or isinstance(val, bool) or val < 0 or val > 0xFFFFFFFF:
                raise ValueError(f"{name}: u32 value out of range: {val!r}")
        elif ctype == "i32":
            if not isinstance(val, int) or isinstance(val, bool) or val < -0x80000000 or val > 0x7FFFFFFF:
                raise ValueError(f"{name}: i32 value out of range: {val!r}")
        else:
            raise ValueError(f"{name}: unsupported constant type: {ctype!r}")
    return items


def render_lean(items: list[dict]) -> str:
    lines = [
        "/-!",
        "# API & Internal Constants SSOT (`Dxmt9Semantics.ApiConstants`)",
        "",
        "Generated from `formal/specs/d3d9_api_constants.toml` — DO NOT EDIT.",
        "-/",
        "",
        "namespace Dxmt9Semantics.ApiConstants",
        "",
    ]
    for entry in items:
        name = entry["name"]
        val = entry["value"]
        ctype = entry.get("type", "u32")
        if ctype == "u32":
            lines.append(f"def {name} : Nat := {val}")
        else:
            lines.append(f"def {name} : Int := {val}")
    lines.extend(["", "end Dxmt9Semantics.ApiConstants", ""])
    return "\n".join(lines)


def render_hpp(items: list[dict]) -> str:
    lines = [
        "#pragma once",
        "",
        "// Generated from formal/specs/d3d9_api_constants.toml — DO NOT EDIT.",
        "",
        "#include <cstdint>",
        "",
        "namespace dxmt9::api_constants {",
        "",
    ]
    for entry in items:
        name = entry["name"]
        val = entry["value"]
        ctype = entry.get("type", "u32")
        if ctype == "u32":
            lines.append(f"inline constexpr std::uint32_t {name} = {val}u;")
        else:
            lines.append(f"inline constexpr std::int32_t {name} = {val};")
    lines.extend(["", "}  // namespace dxmt9::api_constants", ""])
    return "\n".join(lines)


def render_pe_assert_inc(items: list[dict]) -> str:
    lines = [
        "// Generated from formal/specs/d3d9_api_constants.toml — DO NOT EDIT.",
        "// Compile-time pins verifying dxmt9::api_constants matches <d3d9.h>/<d3d9types.h>.",
        "",
    ]
    for entry in items:
        sdk = entry.get("sdk")
        if not sdk:
            continue
        name = entry["name"]
        ctype = entry.get("type", "u32")
        cast_ty = "std::uint32_t" if ctype == "u32" else "std::int32_t"
        lines.append(
            f"static_assert(static_cast<{cast_ty}>({sdk}) == ::dxmt9::api_constants::{name}, "
            f"\"D3D9 SDK drift: {sdk} != {name}\");"
        )
    lines.append("")
    return "\n".join(lines)


def write_or_check(targets: list[tuple[Path, str]], *, write: bool) -> int:
    if write:
        for path, content in targets:
            path.parent.mkdir(parents=True, exist_ok=True)
            with tempfile.NamedTemporaryFile(
                "w", encoding="utf-8", delete=False, dir=path.parent, suffix=".tmp"
            ) as tmp:
                tmp.write(content)
                tmp_path = Path(tmp.name)
            tmp_path.replace(path)
            print(f"generated: {path.relative_to(REPO_ROOT).as_posix()}")
        return 0

    drifted = False
    for path, expected in targets:
        rel = path.relative_to(REPO_ROOT).as_posix()
        if not path.is_file():
            print(f"gen_api_constants: missing output: {rel}", file=sys.stderr)
            drifted = True
            continue
        actual = path.read_text(encoding="utf-8")
        if actual != expected:
            diff = difflib.unified_diff(
                actual.splitlines(keepends=True),
                expected.splitlines(keepends=True),
                fromfile=rel,
                tofile=f"expected:{rel}",
            )
            sys.stderr.writelines(diff)
            print(f"gen_api_constants: DRIFT detected in {rel}", file=sys.stderr)
            drifted = True
    if drifted:
        print(
            "Run: bash scripts/run_python.sh formal/generator/gen_api_constants.py --write",
            file=sys.stderr,
        )
        return 1
    print(f"gen_api_constants: zero drift across {len(targets)} generated files")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="Verify zero drift (default)")
    mode.add_argument("--write", action="store_true", help="Regenerate outputs in place")
    args = parser.parse_args(argv)

    items = load_constants(DEFAULT_SPEC)
    targets = [
        (OUT_LEAN, render_lean(items)),
        (OUT_HPP, render_hpp(items)),
        (OUT_PE_INC, render_pe_assert_inc(items)),
    ]
    return write_or_check(targets, write=bool(args.write))


if __name__ == "__main__":
    raise SystemExit(main())
