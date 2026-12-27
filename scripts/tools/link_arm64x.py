#!/usr/bin/env python3
"""Link ARM64X hybrid PE DLLs (`d3d9.dll` and `winemetal_dxmt9.dll`).

Combines compiled object/archive trees from a Meson ARM64EC build
(`build-win32-arm64ec`) and a Meson native ARM64 build (`build-win32-arm64`)
using `arm64ec-w64-mingw32-clang++ -shared -marm64x -static`, embedding a
static C++ runtime (`libc++`, `libc++abi`, `libunwind`) for both views so
the resulting ARM64X DLLs have zero MinGW DLL runtime dependencies.
"""
from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

try:
    from scripts.tools.stamp_wine_builtin import has_wine_builtin_signature, stamp_wine_builtin
except ImportError:
    from stamp_wine_builtin import has_wine_builtin_signature, stamp_wine_builtin


REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_ARM64EC_BUILD_DIR = REPO_ROOT / "build-win32-arm64ec"
DEFAULT_ARM64_BUILD_DIR = REPO_ROOT / "build-win32-arm64"
DEFAULT_OUTPUT_DIR = REPO_ROOT / "build-win32-arm64x"

D3D9_DEF = REPO_ROOT / "src" / "win32" / "d3d9.def"
WINEMETAL_DEF = REPO_ROOT / "src" / "winemetal" / "winemetal.def"

D3D9_REQUIRED_EXPORTS = (
    "Direct3DCreate9",
    "Direct3DCreate9Ex",
    "Direct3DCreate9On12",
    "Direct3DShaderValidatorCreate9",
    "D3DPERF_BeginEvent",
    "D3DPERF_EndEvent",
    "D3DPERF_GetStatus",
    "D3DPERF_QueryRepeatFrame",
    "D3DPERF_SetMarker",
    "D3DPERF_SetOptions",
    "D3DPERF_SetRegion",
    "DebugSetMute",
)
WINEMETAL_REQUIRED_EXPORTS = ("dxmt9_winemetal_unix_call",)

FORBIDDEN_DLL_IMPORTS = ("libc++.dll", "libunwind.dll")


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def verify_bridge_abi_lockstep(arm64ec_dir: Path, arm64_dir: Path) -> Path:
    ec_header = arm64ec_dir / "dxmt9_bridge_ops.generated.h"
    a64_header = arm64_dir / "dxmt9_bridge_ops.generated.h"
    missing = [p for p in (ec_header, a64_header) if not p.is_file()]
    if missing:
        joined = "\n  ".join(str(p) for p in missing)
        raise FileNotFoundError(f"missing generated bridge ABI header(s):\n  {joined}")
    ec_hash = sha256_file(ec_header)
    a64_hash = sha256_file(a64_header)
    if ec_hash != a64_hash:
        raise RuntimeError(
            "bridge ABI hash mismatch between ARM64EC and ARM64 build trees:\n"
            f"  {ec_hash}  {ec_header}\n"
            f"  {a64_hash}  {a64_header}"
        )
    return ec_header


def resolve_mingw_root(explicit: Path | None) -> Path:
    if explicit is not None:
        return explicit.resolve()
    compiler = shutil.which("arm64ec-w64-mingw32-clang++")
    if compiler:
        candidate = Path(compiler).resolve().parent.parent
        if (candidate / "aarch64-w64-mingw32" / "lib").is_dir():
            return candidate
    home_candidate = Path.home() / "llvm-mingw"
    if (home_candidate / "aarch64-w64-mingw32" / "lib").is_dir():
        return home_candidate
    raise FileNotFoundError(
        "could not locate llvm-mingw root; pass --mingw-root or add ~/llvm-mingw/bin to PATH"
    )


def collect_target_objects(obj_dir: Path) -> list[Path]:
    if not obj_dir.is_dir():
        raise FileNotFoundError(f"object directory not found: {obj_dir}")
    objs = sorted(
        list(obj_dir.glob("*.obj")) + list(obj_dir.glob("*.o"))
    )
    if not objs:
        raise FileNotFoundError(f"no compiled objects found in {obj_dir}")
    return objs


def collect_existing_archives(build_dir: Path, rel_paths: tuple[str, ...]) -> list[Path]:
    archives: list[Path] = []
    for rel in rel_paths:
        candidate = build_dir / rel
        if not candidate.is_file():
            raise FileNotFoundError(f"required static archive not found: {candidate}")
        archives.append(candidate)
    return archives


def arm64_static_runtime_inputs(mingw_root: Path) -> list[str]:
    a64_lib = mingw_root / "aarch64-w64-mingw32" / "lib"
    ordered_files = [
        a64_lib / "dllcrt2.o",
        a64_lib / "crtbegin.o",
        a64_lib / "libc++.a",
        a64_lib / "libc++abi.a",
        a64_lib / "libunwind.a",
        a64_lib / "libmingw32.a",
        a64_lib / "libmoldname.a",
        a64_lib / "libmingwex.a",
        a64_lib / "libucrt.a",
        a64_lib / "libdxguid.a",
        a64_lib / "libgdi32.a",
        a64_lib / "libuser32.a",
        a64_lib / "libadvapi32.a",
        a64_lib / "libshell32.a",
        a64_lib / "libkernel32.a",
    ]
    if (a64_lib / "libwinpthread.a").is_file():
        ordered_files.insert(ordered_files.index(a64_lib / "libmingw32.a"), a64_lib / "libwinpthread.a")
    ordered_files.append(a64_lib / "crtend.o")

    missing = [str(p) for p in ordered_files if not p.is_file()]
    if missing:
        raise FileNotFoundError("missing ARM64 MinGW runtime input(s): " + ", ".join(missing))
    return [str(p) for p in ordered_files]


def prepare_wine_no_tls_archive(
    archive: Path,
    llvm_ar: Path,
    scratch_dir: Path,
) -> Path:
    stripped = scratch_dir / f"{archive.stem}_no_tls_{hashlib.sha256(str(archive).encode()).hexdigest()[:8]}.a"
    shutil.copy2(archive, stripped)
    members = subprocess.check_output(
        [str(llvm_ar), "t", str(stripped)], text=True
    ).splitlines()
    tls_members = [m for m in members if "tls.o" in m]
    if tls_members:
        subprocess.run(
            [str(llvm_ar), "d", str(stripped), *tls_members],
            check=True,
        )
    return stripped


def collect_wine_builtin_inputs(
    wine_root: Path | None,
    is_build_tree: bool,
    subdir: str,
    llvm_ar: Path,
    scratch_dir: Path,
) -> list[str]:
    if wine_root is None:
        return []
    if is_build_tree:
        crt0 = wine_root / "libs" / "winecrt0" / subdir / "libwinecrt0.a"
        if not crt0.is_file():
            crt0 = wine_root / "dlls" / "winecrt0" / subdir / "libwinecrt0.a"
        ntdll = wine_root / "dlls" / "ntdll" / subdir / "libntdll.a"
        dbghelp = wine_root / "dlls" / "dbghelp" / subdir / "libdbghelp.a"
    else:
        lib_dir = wine_root / "lib" / "wine" / subdir
        crt0 = lib_dir / "libwinecrt0.a"
        ntdll = lib_dir / "libntdll.a"
        dbghelp = lib_dir / "libdbghelp.a"
    for path in (crt0, ntdll, dbghelp):
        if not path.is_file():
            raise FileNotFoundError(f"missing Wine builtin archive: {path}")
    crt0_no_tls = prepare_wine_no_tls_archive(crt0, llvm_ar, scratch_dir)
    return [str(crt0_no_tls), str(ntdll), str(dbghelp)]


def link_one_arm64x_dll(
    *,
    compiler: Path,
    def_path: Path,
    ec_objs: list[Path],
    ec_archives: list[Path],
    arm64_objs: list[Path],
    arm64_archives: list[Path],
    ec_extra_inputs: list[str],
    arm64_extra_inputs: list[str],
    arm64_runtime_inputs: list[str],
    output_dll: Path,
    allow_multiple_def: bool = False,
) -> None:
    output_dll.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        str(compiler),
        "-shared",
        "-marm64x",
        "-static",
        *(str(p) for p in ec_objs),
        *(str(p) for p in ec_archives),
        str(def_path),
        "-ldxguid",
        "-lgdi32",
        "-luser32",
        "-ladvapi32",
        "-lshell32",
        "-lkernel32",
        *ec_extra_inputs,
        *(str(p) for p in arm64_objs),
        *(str(p) for p in arm64_archives),
        f"-Wl,-Xlink=-defarm64native:{def_path}",
        *arm64_extra_inputs,
        *arm64_runtime_inputs,
        "-o",
        str(output_dll),
    ]
    if allow_multiple_def:
        cmd.append("-Wl,--allow-multiple-definition")
    subprocess.run(cmd, check=True)


def parse_readobj_views_detailed(
    readobj_text: str,
) -> tuple[dict[str, set[str]], dict[str, set[str]], list[str]]:
    """Return (exports_by_view, imports_by_view_lower, format_headers)."""
    current_view = "native"
    exports_by_view: dict[str, set[str]] = {"native": set(), "hybrid": set()}
    imports_by_view: dict[str, set[str]] = {"native": set(), "hybrid": set()}
    formats: list[str] = []
    section = ""
    for raw in readobj_text.splitlines():
        line = raw.strip()
        if line.startswith("HybridObject {"):
            current_view = "hybrid"
            section = ""
            continue
        if line.startswith("Format: "):
            formats.append(line.split("Format: ", 1)[1].strip())
            continue
        if line.startswith("Export {"):
            section = "export"
            continue
        if line.startswith("Import {"):
            section = "import"
            continue
        if line == "}":
            section = ""
            continue
        if section == "export" and line.startswith("Name: "):
            name = line.split("Name: ", 1)[1].strip()
            if name:
                exports_by_view[current_view].add(name)
        elif section == "import" and line.startswith("Name: "):
            dll_name = line.split("Name: ", 1)[1].strip().lower()
            if dll_name:
                imports_by_view[current_view].add(dll_name)
    return exports_by_view, imports_by_view, formats


def parse_readobj_views(readobj_text: str) -> tuple[dict[str, set[str]], set[str], list[str]]:
    """Return (exports_by_view, imported_dlls_lower, format_headers)."""
    exports_by_view, imports_by_view, formats = parse_readobj_views_detailed(readobj_text)
    imported_dlls = imports_by_view["native"] | imports_by_view["hybrid"]
    return exports_by_view, imported_dlls, formats


def verify_arm64x_dll(
    llvm_readobj: Path,
    dll_path: Path,
    required_exports: tuple[str, ...],
    *,
    require_builtin: bool = False,
    required_imports: tuple[str, ...] = (),
) -> None:
    if not dll_path.is_file():
        raise FileNotFoundError(f"linked ARM64X DLL missing: {dll_path}")
    text = subprocess.check_output(
        [
            str(llvm_readobj),
            "--file-headers",
            "--coff-exports",
            "--coff-imports",
            str(dll_path),
        ],
        text=True,
    )
    exports_by_view, imports_by_view, formats = parse_readobj_views_detailed(text)
    imported_dlls = imports_by_view["native"] | imports_by_view["hybrid"]
    if "COFF-ARM64X" not in formats or "COFF-ARM64EC" not in formats:
        raise RuntimeError(
            f"{dll_path}: expected COFF-ARM64X + hybrid COFF-ARM64EC formats, got {formats}"
        )
    for view in ("native", "hybrid"):
        missing = [sym for sym in required_exports if sym not in exports_by_view[view]]
        if missing:
            raise RuntimeError(
                f"{dll_path}: missing export(s) in {view} view: {', '.join(missing)}"
            )
        missing_imports = [
            dll for dll in required_imports if dll.lower() not in imports_by_view[view]
        ]
        if missing_imports:
            raise RuntimeError(
                f"{dll_path}: missing import(s) in {view} view: {', '.join(missing_imports)}"
            )
    bad_imports = [dll for dll in FORBIDDEN_DLL_IMPORTS if dll in imported_dlls]
    if bad_imports:
        raise RuntimeError(
            f"{dll_path}: unexpected dynamic C++ runtime import(s): {', '.join(bad_imports)}"
        )
    if require_builtin and not has_wine_builtin_signature(dll_path):
        raise RuntimeError(f"{dll_path}: missing Wine builtin DLL signature")


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Link ARM64X hybrid d3d9.dll and winemetal_dxmt9.dll from ARM64EC and ARM64 builds."
    )
    parser.add_argument("--arm64ec-build-dir", type=Path, default=DEFAULT_ARM64EC_BUILD_DIR)
    parser.add_argument("--arm64-build-dir", type=Path, default=DEFAULT_ARM64_BUILD_DIR)
    parser.add_argument("--output-dir", type=Path, default=DEFAULT_OUTPUT_DIR)
    parser.add_argument("--mingw-root", type=Path, default=None)
    parser.add_argument(
        "--builtin",
        action="store_true",
        help="Link and stamp standalone Wine builtin ARM64X DLLs (d3d9.dll imports winemetal_dxmt9.dll).",
    )
    parser.add_argument("--winebuild", type=Path, default=None)
    parser.add_argument("--wine-install-path", type=Path, default=None)
    parser.add_argument("--wine-build-path", type=Path, default=None)
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    arm64ec_dir = args.arm64ec_build_dir.resolve()
    arm64_dir = args.arm64_build_dir.resolve()
    output_dir = args.output_dir.resolve()
    mingw_root = resolve_mingw_root(args.mingw_root)

    compiler = mingw_root / "bin" / "arm64ec-w64-mingw32-clang++"
    llvm_ar = mingw_root / "bin" / "llvm-ar"
    llvm_readobj = mingw_root / "bin" / "llvm-readobj"
    for tool in (compiler, llvm_ar, llvm_readobj):
        if not tool.is_file():
            raise FileNotFoundError(f"required toolchain binary not found: {tool}")

    abi_header = verify_bridge_abi_lockstep(arm64ec_dir, arm64_dir)
    arm64_runtime = arm64_static_runtime_inputs(mingw_root)

    winemetal_ec_objs = collect_target_objects(arm64ec_dir / "src" / "winemetal" / "winemetal_dxmt9.dll.p")
    winemetal_a64_objs = collect_target_objects(arm64_dir / "src" / "winemetal" / "winemetal_dxmt9.dll.p")
    winemetal_ec_archives = collect_existing_archives(arm64ec_dir, ("src/util/libdxmt9_util.a",))
    winemetal_a64_archives = collect_existing_archives(arm64_dir, ("src/util/libdxmt9_util.a",))

    d3d9_ec_objs = collect_target_objects(arm64ec_dir / "src" / "win32" / "d3d9.dll.p")
    d3d9_a64_objs = collect_target_objects(arm64_dir / "src" / "win32" / "d3d9.dll.p")
    d3d9_archive_rels = (
        "src/d3d9/libdxmt9_d3d9_forwarder.a",
        "src/d3d9/libdxmt9_pe_core.a",
        "src/util/libdxmt9_util.a",
    )
    d3d9_ec_archives = collect_existing_archives(arm64ec_dir, d3d9_archive_rels)
    d3d9_a64_archives = collect_existing_archives(arm64_dir, d3d9_archive_rels)

    output_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(abi_header, output_dir / "dxmt9_bridge_ops.generated.h")

    winemetal_out = output_dir / "src" / "winemetal" / "winemetal_dxmt9.dll"
    d3d9_out = output_dir / "src" / "win32" / "d3d9.dll"

    with tempfile.TemporaryDirectory() as td:
        scratch = Path(td)
        wine_root = args.wine_build_path or args.wine_install_path
        is_build_tree = args.wine_build_path is not None
        has_wine_tree = wine_root is not None
        builtin_mode = args.builtin or has_wine_tree or (args.winebuild is not None)
        wine_inputs = collect_wine_builtin_inputs(
            wine_root.resolve() if wine_root else None,
            is_build_tree,
            "aarch64-windows",
            llvm_ar,
            scratch,
        )

        # Ensure compiler bin dir is on PATH so clang invokes its sibling ld.lld/llvm-* cleanly.
        env_path = os.environ.get("PATH", "")
        bin_str = str(mingw_root / "bin")
        if bin_str not in env_path.split(os.pathsep):
            os.environ["PATH"] = f"{bin_str}{os.pathsep}{env_path}"

        link_one_arm64x_dll(
            compiler=compiler,
            def_path=WINEMETAL_DEF,
            ec_objs=winemetal_ec_objs,
            ec_archives=winemetal_ec_archives,
            arm64_objs=winemetal_a64_objs,
            arm64_archives=winemetal_a64_archives,
            ec_extra_inputs=wine_inputs,
            arm64_extra_inputs=[],
            arm64_runtime_inputs=arm64_runtime,
            output_dll=winemetal_out,
            allow_multiple_def=has_wine_tree,
        )

        d3d9_extra_ec: list[str] = []
        d3d9_extra_arm64: list[str] = []
        if builtin_mode:
            ec_imp_lib = arm64ec_dir / "src" / "winemetal" / "winemetal_dxmt9.dll.a"
            a64_imp_lib = arm64_dir / "src" / "winemetal" / "winemetal_dxmt9.dll.a"
            for imp_lib in (ec_imp_lib, a64_imp_lib):
                if not imp_lib.is_file():
                    raise FileNotFoundError(f"missing builtin import library: {imp_lib}")
            d3d9_extra_ec.append(str(ec_imp_lib))
            d3d9_extra_arm64.append(str(a64_imp_lib))

        link_one_arm64x_dll(
            compiler=compiler,
            def_path=D3D9_DEF,
            ec_objs=d3d9_ec_objs,
            ec_archives=d3d9_ec_archives,
            arm64_objs=d3d9_a64_objs,
            arm64_archives=d3d9_a64_archives,
            ec_extra_inputs=d3d9_extra_ec,
            arm64_extra_inputs=d3d9_extra_arm64,
            arm64_runtime_inputs=arm64_runtime,
            output_dll=d3d9_out,
            allow_multiple_def=has_wine_tree,
        )

        if builtin_mode:
            if args.winebuild is not None:
                winebuild = args.winebuild.resolve()
                subprocess.run([str(winebuild), "--builtin", str(winemetal_out)], check=True)
                subprocess.run([str(winebuild), "--builtin", str(d3d9_out)], check=True)
            else:
                stamp_wine_builtin(winemetal_out)
                stamp_wine_builtin(d3d9_out)

    verify_arm64x_dll(
        llvm_readobj,
        winemetal_out,
        WINEMETAL_REQUIRED_EXPORTS,
        require_builtin=builtin_mode,
    )
    verify_arm64x_dll(
        llvm_readobj,
        d3d9_out,
        D3D9_REQUIRED_EXPORTS,
        require_builtin=builtin_mode,
        required_imports=("winemetal_dxmt9.dll",) if builtin_mode else (),
    )

    print(f"linked and verified ARM64X hybrid DLLs:\n  {winemetal_out}\n  {d3d9_out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
