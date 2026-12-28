#!/usr/bin/env python3
"""Audit C, C++, and Objective-C++ baseline style and boundary hygiene."""

from __future__ import annotations

import re
import sys
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
SOURCE_ROOTS = ("include", "src")
BASELINE_STYLE_ROOTS = (
    "include",
    "src",
    "tests",
    "tools",
    "benchmarks",
)
SOURCE_EXTS = {".c", ".h", ".cpp", ".hpp", ".mm", ".m"}
HEADER_EXTS = {".h", ".hpp"}
CPP_EXTS = {".cpp", ".hpp", ".mm"}

RESERVED_GUARD_RE = re.compile(r"^\s*#ifndef\s+(_[A-Z0-9_]+_H(?:PP)?)\b", re.M)
USING_NS_STD_RE = re.compile(r"^\s*using\s+namespace\s+std\s*;", re.M)
APPLE_IMPORT_RE = re.compile(
    r"^\s*#(?:import\b|include\s*<(?:Metal|Foundation|QuartzCore|AppKit|CoreGraphics|objc)/)",
    re.M,
)
UNIX_MEMPTR_RE = re.compile(r"\bWMT(?:Const)?MemoryPointer\b|\.get(?:_accessible_or_null)?\s*\(")
C_INC_HPP_RE = re.compile(r'^\s*#include\s+"[^"]+\.hpp"', re.M)
TESTS_RELATIVE_ROOT_INCLUDE_RE = re.compile(
    r'^\s*#include\s+"(?:\.\./)+(?:src|include|dxmt9|d3d9)/', re.M
)
RUNTIME_ASSERT_MACRO_RE = re.compile(r"\bassert\s*\(")
SRC_RELATIVE_PARENT_INCLUDE_RE = re.compile(r'^\s*#include\s+"\.\./', re.M)
LEGACY_WMT_TOKEN_RE = re.compile(r"\b(?:WMT::|WMT[A-Z])")
LEGACY_DXMT_ENV_LITERAL_RE = re.compile(r'"DXMT_(?!9)[A-Z0-9_]+"')
MANUAL_MRC_RETAIN_RELEASE_RE = re.compile(
    r"\[\s*[A-Za-z0-9_().>-]+\s+(?:retain|release|autorelease)\s*\]"
)
RAW_GETENV_RE = re.compile(r"\b(?:std::)?getenv\s*\(")
PP_IF_OPEN_RE = re.compile(r"^#\s*if(?:n?def)?\b")
PP_ENDIF_RE = re.compile(r"^#\s*endif\b")
INCLUDE_DIRECTIVE_RE = re.compile(r'^#\s*include\s+([<"][^>"]+[>"])')
QUOTED_INCLUDE_RE = re.compile(r'^\s*#include\s+"([^"]+)"', re.M)
INCLUDE_DIRS_CALL_RE = re.compile(r"\binclude_directories\s*\((.*?)\)", re.S)
PARENT_INC_ARG_RE = re.compile(r"""['"]\.\.(?:/\.\.)*(?:/src)?['"]""")
DXMT9_DOMAIN_RE = r"(?:metal_base|metal|resources|shader|pipeline|present|perf|tracing|observations)"
PE_FORBIDDEN_INCLUDE_RE = re.compile(
    rf"^(?:.*/)?(?:provider|core|bridge)/"
    rf"|^(?:\.\./)+dxmt9/"
    rf"|^(?:dxmt9/)?{DXMT9_DOMAIN_RE}/"
)
WIRE_FORBIDDEN_INCLUDE_RE = re.compile(
    rf"^(?:.*/)?(?:pe|core|provider|bridge)/"
    rf"|^(?:\.\./)+dxmt9/"
    rf"|^(?:dxmt9/)?{DXMT9_DOMAIN_RE}/"
)
D3D9_UNIX_FORBIDDEN_INCLUDE_RE = re.compile(r"^(?:.*/)?pe/|^(?:.*/)?d3d9_pe_")
SHADER_FORBIDDEN_INCLUDE_RE = re.compile(
    r"^(?:\.\./)*(?:metal_base|metal|pipeline|present|resources|winemetal|d3d9)/"
)
METAL_BASE_FORBIDDEN_INCLUDE_RE = re.compile(
    r"^(?:\.\./)*(?:metal|pipeline|present|resources|shader|perf|tracing|observations|d3d9|winemetal)/"
)
PIPELINE_FORBIDDEN_INCLUDE_RE = re.compile(r"^(?:\.\./)*metal/")
PRESENT_FORBIDDEN_INCLUDE_RE = re.compile(r"^(?:\.\./)*metal/")
RESOURCES_FORBIDDEN_INCLUDE_RE = re.compile(r"^(?:\.\./)*metal/")
TRACING_FORBIDDEN_INCLUDE_RE = re.compile(
    r"^(?:\.\./)*(?:observations|perf|metal_base|metal|resources|shader|pipeline|present)/"
)
OBSERVATIONS_FORBIDDEN_INCLUDE_RE = re.compile(r"^(?:\.\./)*perf/")
DXMT9_FORBIDDEN_D3D9_RE = re.compile(r"^(?:\.\./)*d3d9/(?:pe|core|provider|bridge)/")
SHADER_TEST_FORBIDDEN_INCLUDE_RE = re.compile(r"^(?:d3d9|winemetal|pe|core|provider|bridge)/")
TEST_INTERNAL_ALLOW_PREFIXES = {
    "pe": ("pe/",),
    "bridge": ("provider/",),
    "core": ("core/",),
    "shader": ("shader/",),
    "resources": ("resources/",),
    "pipeline": ("pipeline/",),
    "present": ("present/",),
    "metal": ("metal/",),
    "observability": ("tracing/", "observations/", "perf/"),
    "support": ("core/", "perf/"),
}
UTIL_FORBIDDEN_INCLUDE_RE = re.compile(
    rf"^(?:dxmt9|d3d9|winemetal)/|^{DXMT9_DOMAIN_RE}/|^(?:\.\./){{2,}}"
)


def is_pe_side(rel: str) -> bool:
    if rel.startswith(("src/d3d8/", "src/d3d9/pe/", "src/d3d9/wire/", "src/win32/")):
        return True
    if rel.startswith("src/winemetal/") and not rel.startswith("src/winemetal/unix/"):
        return True
    return False


def is_apple_framework_forbidden(rel: str) -> bool:
    return (
        is_pe_side(rel)
        or rel.startswith("src/d3d9/")
        or rel.startswith("src/util/")
        or rel.startswith("src/dxmt9/shader/")
    )


def audit_test_boundaries(path: Path, rel: str, text: str) -> list[str]:
    errors: list[str] = []
    if SRC_RELATIVE_PARENT_INCLUDE_RE.search(text):
        errors.append(f"{rel}: uses relative '../' include (use Meson include_directories or -I)")
    if not rel.startswith("tests/native/"):
        return errors

    parts = rel.split("/")
    if len(parts) < 4:
        return errors
    dom = parts[2]
    if path.name.startswith("wmt_"):
        errors.append(f"{rel}: legacy 'wmt_' test filename prefix is retired")
    if path.suffix == ".mm" and path.stem.endswith("_spec") and not path.stem.endswith("_gpu_spec"):
        errors.append(f"{rel}: Metal GPU .mm spec must use *_gpu_spec.mm suffix")
    if dom in {"pe", "bridge", "core", "support"}:
        if path.suffix in {".mm", ".m"}:
            errors.append(f"{rel}: {dom} test domain must not contain Objective-C++ (.mm/.m) sources")
        if APPLE_IMPORT_RE.search(text):
            errors.append(f"{rel}: {dom} test domain must not include Apple or Metal frameworks")
    elif path.suffix in {".cpp", ".hpp", ".h"} and APPLE_IMPORT_RE.search(text):
        errors.append(f"{rel}: C++ test source must not include Apple or Metal frameworks (use .mm if GPU-bound)")

    allowed_internal = TEST_INTERNAL_ALLOW_PREFIXES.get(dom, ())
    for match in QUOTED_INCLUDE_RE.finditer(text):
        inc = match.group(1)
        if inc.endswith("_internal.hpp") and "/" in inc and not inc.startswith(allowed_internal):
            errors.append(
                f"{rel}: cross-domain internal header include '{inc}' is forbidden in tests/native/{dom}/"
            )
        if dom == "pe" and PE_FORBIDDEN_INCLUDE_RE.search(inc):
            errors.append(f"{rel}: pe test must not include non-PE header '{inc}'")
        elif dom == "shader" and SHADER_TEST_FORBIDDEN_INCLUDE_RE.search(inc):
            errors.append(f"{rel}: shader test must not include d3d9/winemetal header '{inc}'")
        elif dom in {"resources", "pipeline", "present"} and re.match(r"^(?:pe/|d3d9_pe_)", inc):
            errors.append(f"{rel}: {dom} test must not include PE header '{inc}'")
        if dom in {"pipeline", "present"} and inc.startswith("metal/"):
            errors.append(f"{rel}: {dom} test must not include metal/ header '{inc}'")
        if dom == "observability" and path.suffix != ".mm" and re.match(r"^(?:pe/|d3d9_pe_|metal/)", inc):
            errors.append(f"{rel}: observability CPU test must not include PE/metal header '{inc}'")
    return errors


def audit_file(path: Path, rel: str, check_boundaries: bool = True) -> list[str]:
    errors: list[str] = []
    raw = path.read_bytes()
    if b"\r\n" in raw:
        errors.append(f"{rel}: contains CRLF line endings")

    text = raw.decode("utf-8", errors="replace")
    lines = text.splitlines()

    if any(line.endswith((" ", "\t")) for line in lines):
        errors.append(f"{rel}: contains trailing whitespace")

    if "\t" in text:
        errors.append(f"{rel}: contains tab characters (use 2 spaces)")

    skip_pragma_once = rel.startswith("tests/verification/fuzz/") and rel.endswith("_abi.h")
    if path.suffix in HEADER_EXTS and not rel.endswith(".inc.hpp"):
        head = "\n".join(lines[:30])
        if not skip_pragma_once and "#pragma once" not in head:
            errors.append(f"{rel}: header missing '#pragma once' in first 30 lines")
        guard_match = RESERVED_GUARD_RE.search(head)
        if guard_match:
            guard_name = guard_match.group(1)
            if re.search(rf"^\s*#define\s+{re.escape(guard_name)}\b", head, re.M):
                errors.append(f"{rel}: uses reserved underscore include guard '{guard_name}'")

    if path.suffix == ".c":
        if C_INC_HPP_RE.search(text):
            errors.append(f"{rel}: C source includes a '.hpp' header")

    if rel.startswith(("src/", "include/")):
        if_depth = 0
        seen_includes: set[str] = set()
        for lineno, line in enumerate(lines, start=1):
            code = line.split("//", 1)[0].strip()
            if PP_IF_OPEN_RE.match(code):
                if_depth += 1
                continue
            if PP_ENDIF_RE.match(code):
                if_depth = max(0, if_depth - 1)
                continue
            if if_depth > 0:
                continue
            inc_m = INCLUDE_DIRECTIVE_RE.match(code)
            if not inc_m:
                continue
            inc_target = inc_m.group(1)
            if inc_target[1:-1].endswith((".inc", ".inc.hpp", ".generated.h")):
                continue
            if inc_target in seen_includes:
                errors.append(f"{rel}:{lineno}: duplicate top-level #include {inc_target}")
            seen_includes.add(inc_target)

    if path.suffix in CPP_EXTS:
        if USING_NS_STD_RE.search(text):
            errors.append(f"{rel}: uses 'using namespace std;'")

    if rel.startswith("tests/") and TESTS_RELATIVE_ROOT_INCLUDE_RE.search(text):
        errors.append(
            f"{rel}: uses relative traversal include into src/ or include/ (use Meson include_directories)"
        )
    if rel.startswith(("tests/", "benchmarks/")):
        errors.extend(audit_test_boundaries(path, rel, text))

    if rel.startswith(("src/", "tests/")):
        non_comment = "\n".join(line.split("//", 1)[0] for line in lines)
        if RUNTIME_ASSERT_MACRO_RE.search(non_comment):
            errors.append(
                f"{rel}: uses standard assert() (use release-safe checks / require() in tests)"
            )

    if rel.startswith(("src/", "include/", "tools/", "tests/")):
        non_comment = "\n".join(line.split("//", 1)[0] for line in lines)
        match = LEGACY_DXMT_ENV_LITERAL_RE.search(non_comment)
        if match:
            errors.append(
                f"{rel}: uses legacy env prefix {match.group(0)} (use DXMT9_*)"
            )
    if rel.startswith(("src/", "include/", "tests/")):
        non_comment = "\n".join(line.split("//", 1)[0] for line in lines)
        wmt_match = LEGACY_WMT_TOKEN_RE.search(non_comment)
        if wmt_match:
            errors.append(
                f"{rel}: uses retired WMT symbol {wmt_match.group(0)} (use dxmt9::metal_base types in src/dxmt9/metal_base/)"
            )

    if (
        (rel.startswith("src/dxmt9/") or rel.startswith("tests/"))
        and not rel.startswith("src/dxmt9/metal_base/")
        and path.suffix in {".mm", ".m", ".hpp", ".h"}
    ):
        for lineno, line in enumerate(lines, start=1):
            code = line.split("//", 1)[0]
            if (
                rel == "src/dxmt9/present/wsi/dxmt9_presenter_macdrv.mm"
                and code.strip() in {"[(id)obj retain];", "[(id)obj release];"}
            ):
                continue
            mrc_match = MANUAL_MRC_RETAIN_RELEASE_RE.search(code)
            if mrc_match:
                errors.append(
                    f"{rel}:{lineno}: manual MRC '{mrc_match.group(0)}' outside metal_base/ "
                    f"(use metal_direct::ScopedObjC / adoptObjC)"
                )

    if not check_boundaries:
        return errors

    if rel.startswith(("src/", "include/")):
        non_comment = "\n".join(line.split("//", 1)[0] for line in lines)
        if rel not in {"src/util/config/config.hpp", "src/util/config/config.cpp"}:
            if RAW_GETENV_RE.search(non_comment):
                errors.append(
                    f"{rel}: direct getenv() call (use dxmt9::util::getenv* in config/config.hpp)"
                )
        if SRC_RELATIVE_PARENT_INCLUDE_RE.search(text):
            errors.append(
                f"{rel}: uses relative '../' include (use Meson include_directories domain path)"
            )

    if is_apple_framework_forbidden(rel) and APPLE_IMPORT_RE.search(text):
        errors.append(f"{rel}: non-Metal / PE / util / shader code must not include/import Apple or Metal frameworks")

    if rel.startswith("src/winemetal/unix/") and UNIX_MEMPTR_RE.search(text):
        errors.append(
            f"{rel}: unix-side winemetal must not reference or dereference WMTMemoryPointer"
        )

    if rel.startswith("src/dxmt9/shader/") and path.suffix in {".mm", ".m"}:
        errors.append(
            f"{rel}: pure-C++ shader domain must not contain Objective-C++ (.mm/.m) sources"
        )

    if rel.startswith("src/") and not rel.startswith("src/dxmt9/metal_base/") and "(__bridge" in text:
        errors.append(
            f"{rel}: scattered (__bridge ...) cast must be centralized in src/dxmt9/metal_base/dxmt9_metal_direct.hpp"
        )

    parts = rel.split("/")
    src_domain = parts[2] if len(parts) >= 3 else ""
    for match in QUOTED_INCLUDE_RE.finditer(text):
        inc = match.group(1)
        if rel.startswith("src/") and inc.endswith("_internal.hpp") and "/" in inc:
            if not (src_domain and inc.startswith(f"{src_domain}/")):
                errors.append(
                    f"{rel}: cross-domain include of internal header '{inc}' (internal headers are domain-private)"
                )
        if inc.startswith(("dxmt9/", "d3d9/", "util/", "winemetal/")):
            if (REPO_ROOT / "src" / inc).exists() and not (REPO_ROOT / "include" / inc).exists():
                errors.append(
                    f"{rel}: include '{inc}' relies on -Isrc or collides with public include/ namespace"
                )

        if rel.startswith("src/d3d9/pe/") and PE_FORBIDDEN_INCLUDE_RE.search(inc):
            errors.append(
                f"{rel}: PE-side code must not include '{inc}'"
            )
        elif rel.startswith("src/d3d9/wire/") and WIRE_FORBIDDEN_INCLUDE_RE.search(inc):
            errors.append(
                f"{rel}: shared wire schema must not include '{inc}'"
            )
        elif rel.startswith(("src/d3d9/core/", "src/d3d9/provider/", "src/d3d9/bridge/")) and D3D9_UNIX_FORBIDDEN_INCLUDE_RE.search(inc):
            errors.append(
                f"{rel}: d3d9 unix domain must not include PE header '{inc}'"
            )

        if rel.startswith("src/dxmt9/shader/") and SHADER_FORBIDDEN_INCLUDE_RE.search(inc):
            errors.append(
                f"{rel}: pure-C++ shader domain must not include '{inc}'"
            )
        elif rel.startswith("src/dxmt9/metal_base/") and METAL_BASE_FORBIDDEN_INCLUDE_RE.search(inc):
            errors.append(
                f"{rel}: pure-leaf metal_base domain must not include '{inc}'"
            )
        elif rel.startswith("src/dxmt9/pipeline/") and PIPELINE_FORBIDDEN_INCLUDE_RE.search(inc):
            errors.append(
                f"{rel}: pipeline domain must not include '{inc}' (locks metal<->pipeline cycle broken)"
            )
        elif rel.startswith("src/dxmt9/present/") and PRESENT_FORBIDDEN_INCLUDE_RE.search(inc):
            errors.append(
                f"{rel}: present domain must not include '{inc}' (locks metal<->present cycle broken)"
            )
        elif rel.startswith("src/dxmt9/resources/") and RESOURCES_FORBIDDEN_INCLUDE_RE.search(inc):
            errors.append(
                f"{rel}: resources domain must not include '{inc}' (locks metal<->resources cycle broken)"
            )
        elif rel.startswith("src/dxmt9/tracing/") and TRACING_FORBIDDEN_INCLUDE_RE.search(inc):
            errors.append(
                f"{rel}: tracing leaf domain must not include '{inc}' (locks tracing<->observations cycle broken)"
            )
        elif rel.startswith("src/dxmt9/observations/") and OBSERVATIONS_FORBIDDEN_INCLUDE_RE.search(inc):
            errors.append(
                f"{rel}: observations domain must not include '{inc}' (locks observations<->perf cycle broken)"
            )

        if rel.startswith("src/dxmt9/") and DXMT9_FORBIDDEN_D3D9_RE.search(inc):
            errors.append(
                f"{rel}: runtime domain must not include d3d9 layer header '{inc}'"
            )

        if rel.startswith("src/util/") and UTIL_FORBIDDEN_INCLUDE_RE.search(inc):
            errors.append(
                f"{rel}: bottom-layer util code must not include '{inc}'"
            )

    return errors


def audit_src_meson_files() -> tuple[list[str], int]:
    errors: list[str] = []
    meson_files = sorted(
        list((REPO_ROOT / "src").rglob("meson.build"))
        + list((REPO_ROOT / "tests").rglob("meson.build"))
    )
    bench_meson = REPO_ROOT / "benchmarks" / "meson.build"
    if bench_meson.exists():
        meson_files.append(bench_meson)
    for meson_path in meson_files:
        rel = meson_path.relative_to(REPO_ROOT).as_posix()
        lines = meson_path.read_text(encoding="utf-8", errors="replace").splitlines()
        stripped = "\n".join(line.split("#", 1)[0] for line in lines)
        for match in INCLUDE_DIRS_CALL_RE.finditer(stripped):
            args_text = match.group(1)
            bad = PARENT_INC_ARG_RE.search(args_text)
            if bad:
                errors.append(
                    f"{rel}: include_directories() exposes parent root {bad.group(0)} (creates -Isrc namespace collision)"
                )
            if rel.startswith(("tests/", "benchmarks/")) and (
                parent_rel := re.search(r"""['"]\.\./[^'"]+['"]""", args_text)
            ):
                errors.append(
                    f"{rel}: include_directories() uses reverse parent path {parent_rel.group(0)}"
                )
        if re.search(r"\bdxmt9_runtime_internal_inc\b", stripped):
            errors.append(
                f"{rel}: references retired flat include bag dxmt9_runtime_internal_inc (use dxmt9_runtime_root_inc)"
            )
        if match := re.search(r"\bdxmt9_d3d9_(?:internal|unix|pe)_inc\b", stripped):
            errors.append(
                f"{rel}: references retired flat include bag {match.group(0)} (use dxmt9_d3d9_root_inc)"
            )
        if rel == "src/dxmt9/meson.build" and re.search(r"""include_directories\(\s*['"]shader['"]\s*\)""", stripped):
            errors.append(
                f"{rel}: exposes flat shader subdir include_directories('shader') (use dxmt9_runtime_root_inc + shader/ prefix)"
            )
        if rel.startswith(("tests/", "benchmarks/")) and re.search(r"""['"](?:\.\./)+src/""", stripped):
            errors.append(
                f"{rel}: references relative src/ source path (export a files() variable from src/*/meson.build)"
            )
    return errors, len(meson_files)


def _expand_meson_foreach_paths(text: str) -> str:
    """Append expanded Meson `foreach var : ['a', ...]` + string-concat paths."""
    expanded: list[str] = [text]
    for match in re.finditer(
        r"foreach\s+([A-Za-z_][A-Za-z0-9_]*)\s*:\s*\[([^\]]*)\](.*?)endforeach",
        text,
        re.S,
    ):
        var = match.group(1)
        items = re.findall(r"['\"]([^'\"]+)['\"]", match.group(2))
        body = match.group(3)
        concat_re = re.compile(
            rf"['\"]([^'\"]*)['\"]\s*\+\s*{re.escape(var)}\s*\+\s*['\"]([^'\"]*)['\"]"
        )
        for prefix, suffix in concat_re.findall(body):
            for item in items:
                expanded.append(f"{prefix}{item}{suffix}")
    return "\n".join(expanded)


def audit_test_registration() -> list[str]:
    errors: list[str] = []
    for path in sorted((REPO_ROOT / "scripts").rglob("test_*.py")):
        rel = path.relative_to(REPO_ROOT).as_posix()
        errors.append(f"{rel}: test_*.py belongs under tests/scripts/, not scripts/")

    tests_meson_texts: list[str] = []
    native_meson_texts: dict[Path, str] = {}
    for meson_path in sorted((REPO_ROOT / "tests").rglob("meson.build")):
        expanded = _expand_meson_foreach_paths(
            meson_path.read_text(encoding="utf-8", errors="replace")
        )
        tests_meson_texts.append(expanded)
        native_meson_texts[meson_path.parent] = expanded
    combined_tests_meson = "\n".join(tests_meson_texts)

    for domain_dir in sorted((REPO_ROOT / "tests" / "native").iterdir()):
        if not domain_dir.is_dir():
            continue
        domain_meson_text = native_meson_texts.get(domain_dir, "")
        for spec_path in sorted(domain_dir.iterdir()):
            if not spec_path.is_file():
                continue
            if spec_path.suffix in {".cpp", ".mm"} and spec_path.stem.endswith("_spec"):
                if spec_path.name not in domain_meson_text:
                    rel = spec_path.relative_to(REPO_ROOT).as_posix()
                    errors.append(
                        f"{rel}: unregistered native spec missing from "
                        f"{(domain_dir / 'meson.build').relative_to(REPO_ROOT).as_posix()}"
                    )

    for py_path in sorted((REPO_ROOT / "tests" / "scripts").glob("test_*.py")):
        rel = py_path.relative_to(REPO_ROOT).as_posix()
        if rel not in combined_tests_meson:
            errors.append(f"{rel}: unregistered Python test missing from tests/**/meson.build")

    verif_prop_dir = REPO_ROOT / "tests" / "verification" / "property"
    if verif_prop_dir.is_dir():
        verif_meson_text = native_meson_texts.get(verif_prop_dir, "")
        for spec_path in sorted(verif_prop_dir.iterdir()):
            if spec_path.is_file() and spec_path.suffix in {".cpp", ".mm"} and spec_path.stem.endswith("_spec"):
                if spec_path.name not in verif_meson_text:
                    rel = spec_path.relative_to(REPO_ROOT).as_posix()
                    errors.append(
                        f"{rel}: unregistered verification spec missing from "
                        "tests/verification/property/meson.build"
                    )

    return errors


def main() -> int:
    boundary_roots = set(SOURCE_ROOTS)
    files: list[tuple[Path, bool]] = []
    for root in BASELINE_STYLE_ROOTS:
        root_dir = REPO_ROOT / root
        if not root_dir.exists():
            continue
        check_boundaries = root in boundary_roots
        for candidate in sorted(root_dir.rglob("*")):
            if candidate.is_file() and candidate.suffix in SOURCE_EXTS:
                rel_cand = candidate.relative_to(REPO_ROOT).as_posix()
                if rel_cand.startswith(("tests/ephyra/out/", "tests/ephyra/target/",
                                        "tests/verification/fuzz/out/", "tests/verification/fuzz/target/")):
                    continue
                files.append((candidate, check_boundaries))

    all_errors: list[str] = []
    for file_path, check_boundaries in files:
        rel = file_path.relative_to(REPO_ROOT).as_posix()
        if rel.startswith("src/") and re.search(r"_test(?:_helpers)?\.", file_path.name):
            all_errors.append(
                f"{rel}: test-only source file must live under tests/ instead of src/"
            )
        all_errors.extend(audit_file(file_path, rel, check_boundaries=check_boundaries))

    for inc_path in sorted((REPO_ROOT / "src").rglob("*.inc")):
        rel = inc_path.relative_to(REPO_ROOT).as_posix()
        inc_text = inc_path.read_text(encoding="utf-8", errors="replace")
        if SRC_RELATIVE_PARENT_INCLUDE_RE.search(inc_text):
            all_errors.append(
                f"{rel}: uses relative '../' include (use Meson include_directories domain path)"
            )

    meson_errors, meson_count = audit_src_meson_files()
    all_errors.extend(meson_errors)
    all_errors.extend(audit_test_registration())

    if all_errors:
        for err in all_errors:
            print(f"code style audit: {err}", file=sys.stderr)
        return 1

    print(f"code style audit ok: {len(files)} files checked, {meson_count} meson files checked")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
