#!/usr/bin/env python3
"""Assemble a clean-room NotProton plugin package for dxmt9 (Rosetta + ARM64/FEX).

Layout produced under --out:
  plugins/dxmt9.conf                  NotProton Steam Compatibility plugin & DXMT9_* knobs
  variants/dxmt9-bridge.conf          Zero-collision runner variant (winemetal_dxmt9.{so,dll})
  dxmt9/bridge/{aarch64,x86_64}-unix/winemetal_dxmt9.so
  dxmt9/bridge/{i386,x86_64,aarch64}-windows/winemetal_dxmt9.dll  (Wine builtin DLL stamped)
  dxmt9/d3d9/i386-windows/{d3d9.dll, libc++.dll, libunwind.dll}   (unstamped native PE)
  dxmt9/d3d9/x86_64-windows/{d3d9.dll, libc++.dll, libunwind.dll} (unstamped native PE)
  dxmt9/d3d8/i386-windows/d3d8.dll                                (unstamped native PE, optional)
  install-notproton.sh, README.txt, LICENSE, CHANGELOG.md, THIRD_PARTY_NOTICES.md,
  SHA256SUMS, manifest.json
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
AUDIT_INSTALL_NAME = REPO_ROOT / "scripts" / "check" / "audit_winemetal_install_names.py"

sys.path.insert(0, str(Path(__file__).resolve().parent))
from stamp_wine_builtin import (  # noqa: E402
    MIN_PE_FILE_SIZE,
    PE_SIGNATURE_OFFSET_FIELD,
    SIGNATURE_END,
    SIGNATURE_OFFSET,
    WINE_BUILTIN_SIGNATURE,
    has_wine_builtin_signature,
)

WINE_BUILTIN_MAGIC = b"Wine builtin DLL"
DEFAULT_X64_MINGW_BIN_DIR = Path.home() / "llvm-mingw" / "x86_64-w64-mingw32" / "bin"
DEFAULT_X86_MINGW_BIN_DIR = Path.home() / "llvm-mingw" / "i686-w64-mingw32" / "bin"


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def is_valid_pe_file(path: Path) -> bool:
    raw = path.read_bytes()
    if len(raw) < MIN_PE_FILE_SIZE or raw[0:2] != b"MZ":
        return False
    (e_lfanew,) = struct.unpack_from("<I", raw, PE_SIGNATURE_OFFSET_FIELD)
    if e_lfanew < SIGNATURE_END or e_lfanew > len(raw) - 4:
        return False
    return raw[e_lfanew : e_lfanew + 4] == b"PE\x00\x00"


def strip_wine_builtin_stamp(src: Path, dst: Path) -> None:
    """Copy a PE DLL and zero any 32-byte 'Wine builtin DLL' DOS stub marker at 0x40..0x60.

    NotProton stages plugin DLLs into prefix system32/syswow64 with WINEDLLOVERRIDES=...=n,b.
    Builtin-built d3d9.dll statically imports winemetal_dxmt9.dll (which stays builtin-stamped
    inside variants/dxmt9-bridge.conf), while stripping the stub marker on staged d3d9/d3d8
    lets Wine load them natively without modifying PE headers or .voltbl VolatileMetadata.
    """
    raw = bytearray(src.read_bytes())
    if len(raw) >= SIGNATURE_END and raw[0:2] == b"MZ" and raw[SIGNATURE_OFFSET:SIGNATURE_OFFSET + 16] == WINE_BUILTIN_MAGIC:
        raw[SIGNATURE_OFFSET:SIGNATURE_END] = b"\x00" * len(WINE_BUILTIN_SIGNATURE)
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(raw)


def codesign_if_macho(path: Path) -> None:
    if not path.is_file() or shutil.which("codesign") is None:
        return
    head = path.read_bytes()[:4]
    if head in (
        b"\xcf\xfa\xed\xfe",
        b"\xce\xfa\xed\xfe",
        b"\xca\xfe\xba\xbe",
        b"\xbe\xba\xfe\xca",
        b"\xfe\xed\xfa\xcf",
        b"\xfe\xed\xfa\xce",
    ):
        subprocess.run(
            ["codesign", "--force", "--sign", "-", str(path)],
            capture_output=True,
            check=False,
        )


def check_bridge_abi_hash(candidates: list[Path]) -> str | None:
    present = [path for path in candidates if path.is_file()]
    if not present:
        return None
    hashes = {path: sha256_file(path) for path in present}
    unique = set(hashes.values())
    if len(unique) != 1:
        details = "\n".join(f"  {digest}  {path}" for path, digest in hashes.items())
        raise RuntimeError(f"bridge ABI hash mismatch across build directories:\n{details}")
    return next(iter(unique))


def copy_optional_runtime_deps(
    search_dirs: list[Path],
    dst_dir: Path,
    staged_files: list[Path],
) -> None:
    for dep in ("libc++.dll", "libunwind.dll"):
        for sdir in search_dirs:
            src = sdir / dep
            if src.is_file():
                dst = dst_dir / dep
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(src, dst)
                staged_files.append(dst)
                break


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--out",
        required=True,
        type=Path,
        help="Output NotProton plugin bundle directory",
    )
    parser.add_argument(
        "--from-bundle",
        type=Path,
        default=None,
        help="Optional assembled dxmt9 release bundle directory (reads unix/, builtin/, and pe/)",
    )
    parser.add_argument("--unix-arm64", type=Path, default=REPO_ROOT / "build-arm64-builtin")
    parser.add_argument("--unix-x64", type=Path, default=REPO_ROOT / "build-x86_64-builtin")
    parser.add_argument(
        "--pe-x86-builtin",
        type=Path,
        default=REPO_ROOT / "build-win32-x86-builtin",
    )
    parser.add_argument(
        "--pe-x64-builtin",
        type=Path,
        default=REPO_ROOT / "build-win32-x64-builtin",
    )
    parser.add_argument(
        "--pe-arm64x-builtin",
        type=Path,
        default=REPO_ROOT / "build-win32-arm64x-builtin",
    )
    parser.add_argument("--x86-mingw-bin-dir", type=Path, default=DEFAULT_X86_MINGW_BIN_DIR)
    parser.add_argument("--x64-mingw-bin-dir", type=Path, default=DEFAULT_X64_MINGW_BIN_DIR)
    parser.add_argument("--version", default=None, help="Version string recorded in manifest.json")
    parser.add_argument(
        "--require-d3d8",
        action="store_true",
        help="Fail packaging if 32-bit i386-windows d3d8.dll is missing",
    )
    parser.add_argument("--tarball", action="store_true", help="Also write <out>.tar.gz and .sha256")
    parser.add_argument("--zip", action="store_true", help="Also write <out>.zip and .sha256")
    parser.add_argument("--skip-install-name-audit", action="store_true")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    out_dir = args.out.resolve()
    if out_dir.exists() and any(out_dir.iterdir()) and not (out_dir / "manifest.json").is_file():
        print(
            f"package_notproton.py: refusing to overwrite non-empty directory without manifest.json: {out_dir}",
            file=sys.stderr,
        )
        return 1

    abi_hash: str | None = None
    version = args.version
    x86_dep_dirs: list[Path] = []
    x64_dep_dirs: list[Path] = []
    d3d8_candidates: list[Path] = []

    if args.from_bundle is not None:
        bundle = args.from_bundle.resolve()
        deploy_json = bundle / "dxmt9-deploy.json"
        if deploy_json.is_file():
            deploy_meta = json.loads(deploy_json.read_text(encoding="utf-8"))
            abi_hash = deploy_meta.get("bridge_abi_hash")
            if version is None:
                version = deploy_meta.get("version")
        unix_candidates = (
            ("aarch64-unix", bundle / "unix" / "aarch64-unix" / "winemetal_dxmt9.so"),
            ("x86_64-unix", bundle / "unix" / "x86_64-unix" / "winemetal_dxmt9.so"),
        )
        bridge_pe_candidates = (
            ("i386-windows", bundle / "builtin" / "i386-windows" / "winemetal_dxmt9.dll"),
            ("x86_64-windows", bundle / "builtin" / "x86_64-windows" / "winemetal_dxmt9.dll"),
            ("aarch64-windows", bundle / "builtin" / "aarch64-windows" / "winemetal_dxmt9.dll"),
        )
        d3d9_x86_src = bundle / "builtin" / "i386-windows" / "d3d9.dll"
        d3d9_x64_src = bundle / "builtin" / "x86_64-windows" / "d3d9.dll"
        d3d9_x64_fallback = bundle / "builtin" / "aarch64-windows" / "d3d9.dll"
        x86_dep_dirs = [bundle / "pe" / "x86", bundle / "builtin" / "i386-windows"]
        x64_dep_dirs = [bundle / "pe" / "x64", bundle / "builtin" / "x86_64-windows"]
        d3d8_candidates = [
            bundle / "builtin" / "i386-windows" / "d3d8.dll",
            bundle / "pe" / "x86" / "d3d8.dll",
        ]
    else:
        unix_arm64 = args.unix_arm64.resolve()
        unix_x64 = args.unix_x64.resolve()
        pe_x86 = args.pe_x86_builtin.resolve()
        pe_x64 = args.pe_x64_builtin.resolve()
        pe_a64x = args.pe_arm64x_builtin.resolve()
        abi_hash = check_bridge_abi_hash([
            unix_arm64 / "dxmt9_bridge_ops.generated.h",
            unix_x64 / "dxmt9_bridge_ops.generated.h",
            pe_x86 / "dxmt9_bridge_ops.generated.h",
            pe_x64 / "dxmt9_bridge_ops.generated.h",
            pe_a64x / "dxmt9_bridge_ops.generated.h",
        ])
        unix_candidates = (
            ("aarch64-unix", unix_arm64 / "src" / "winemetal" / "unix" / "winemetal_dxmt9.so"),
            ("x86_64-unix", unix_x64 / "src" / "winemetal" / "unix" / "winemetal_dxmt9.so"),
        )
        bridge_pe_candidates = (
            ("i386-windows", pe_x86 / "src" / "winemetal" / "winemetal_dxmt9.dll"),
            ("x86_64-windows", pe_x64 / "src" / "winemetal" / "winemetal_dxmt9.dll"),
            ("aarch64-windows", pe_a64x / "src" / "winemetal" / "winemetal_dxmt9.dll"),
        )
        d3d9_x86_src = pe_x86 / "src" / "win32" / "d3d9.dll"
        d3d9_x64_src = pe_x64 / "src" / "win32" / "d3d9.dll"
        d3d9_x64_fallback = pe_a64x / "src" / "win32" / "d3d9.dll"
        x86_dep_dirs = [args.x86_mingw_bin_dir.resolve()]
        x64_dep_dirs = [args.x64_mingw_bin_dir.resolve()]
        d3d8_candidates = [pe_x86 / "src" / "d3d8" / "d3d8.dll"]

    unix_sources: list[tuple[str, Path]] = []
    for arch_label, so_src in unix_candidates:
        if not so_src.is_file():
            continue
        if not args.skip_install_name_audit:
            proc = subprocess.run(
                [sys.executable, str(AUDIT_INSTALL_NAME), str(so_src)],
                text=True,
                capture_output=True,
                check=False,
            )
            if proc.returncode != 0:
                print(proc.stderr or proc.stdout, file=sys.stderr)
                return 1
        unix_sources.append((arch_label, so_src))

    if not unix_sources:
        print("package_notproton.py: no built winemetal_dxmt9.so found", file=sys.stderr)
        return 1

    bridge_pe_sources: list[tuple[str, Path]] = []
    for arch_label, w_src in bridge_pe_candidates:
        if not w_src.is_file():
            continue
        if is_valid_pe_file(w_src) and not has_wine_builtin_signature(w_src):
            print(
                f"package_notproton.py: bridge DLL {w_src} is missing Wine builtin DLL signature",
                file=sys.stderr,
            )
            return 1
        bridge_pe_sources.append((arch_label, w_src))

    if not bridge_pe_sources:
        print("package_notproton.py: no built builtin winemetal_dxmt9.dll found", file=sys.stderr)
        return 1

    stage_d3d9_sources: list[tuple[str, Path, list[Path]]] = []
    if d3d9_x86_src.is_file():
        stage_d3d9_sources.append(("i386-windows", d3d9_x86_src, x86_dep_dirs))
    if d3d9_x64_src.is_file():
        stage_d3d9_sources.append(("x86_64-windows", d3d9_x64_src, x64_dep_dirs))
    elif d3d9_x64_fallback.is_file():
        stage_d3d9_sources.append(("x86_64-windows", d3d9_x64_fallback, []))

    if not stage_d3d9_sources:
        print(
            "package_notproton.py: need at least one builtin-built d3d9.dll (i386-windows or x86_64-windows)",
            file=sys.stderr,
        )
        return 1

    d3d8_src: Path | None = None
    for cand in d3d8_candidates:
        if cand.is_file():
            d3d8_src = cand
            break
    if d3d8_src is None and args.require_d3d8:
        print("package_notproton.py: missing required i386-windows d3d8.dll", file=sys.stderr)
        return 1

    np_assets = REPO_ROOT / "packaging" / "notproton"
    for req_asset in ("dxmt9.conf", "dxmt9-bridge.conf", "install-notproton.sh", "README.txt"):
        if not (np_assets / req_asset).is_file():
            print(
                f"package_notproton.py: missing packaging asset {np_assets / req_asset}",
                file=sys.stderr,
            )
            return 1

    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    staged_files: list[Path] = []
    arches_found: dict[str, list[str]] = {
        "unix": [],
        "bridge_pe": [],
        "stage_pe": [],
    }
    groups_found: list[str] = []

    # 1. Stage bridge variant (winemetal_dxmt9.so + builtin-stamped winemetal_dxmt9.dll).
    for arch_label, so_src in unix_sources:
        dst = out_dir / "dxmt9" / "bridge" / arch_label / "winemetal_dxmt9.so"
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(so_src, dst)
        codesign_if_macho(dst)
        staged_files.append(dst)
        arches_found["unix"].append(arch_label)

    for arch_label, w_src in bridge_pe_sources:
        dst = out_dir / "dxmt9" / "bridge" / arch_label / "winemetal_dxmt9.dll"
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(w_src, dst)
        staged_files.append(dst)
        arches_found["bridge_pe"].append(arch_label)

    # 2. Stage unstamped native PE frontends + matching MinGW runtime DLLs.
    for arch_label, src, dep_dirs in stage_d3d9_sources:
        dst_dir = out_dir / "dxmt9" / "d3d9" / arch_label
        dst = dst_dir / "d3d9.dll"
        strip_wine_builtin_stamp(src, dst)
        staged_files.append(dst)
        copy_optional_runtime_deps(dep_dirs, dst_dir, staged_files)
        arches_found["stage_pe"].append(arch_label)
    groups_found.append("d3d9")

    if d3d8_src is not None:
        dst = out_dir / "dxmt9" / "d3d8" / "i386-windows" / "d3d8.dll"
        strip_wine_builtin_stamp(d3d8_src, dst)
        staged_files.append(dst)
        groups_found.append("d3d8")

    # 3. Copy NotProton .conf manifests, installer, README, and legal notices.
    static_copies = (
        (np_assets / "dxmt9.conf", out_dir / "plugins" / "dxmt9.conf", False),
        (np_assets / "dxmt9-bridge.conf", out_dir / "variants" / "dxmt9-bridge.conf", False),
        (np_assets / "install-notproton.sh", out_dir / "install-notproton.sh", True),
        (np_assets / "README.txt", out_dir / "README.txt", False),
        (REPO_ROOT / "LICENSE", out_dir / "LICENSE", False),
        (REPO_ROOT / "CHANGELOG.md", out_dir / "CHANGELOG.md", False),
        (REPO_ROOT / "THIRD_PARTY_NOTICES.md", out_dir / "THIRD_PARTY_NOTICES.md", False),
    )
    for src, dst, executable in static_copies:
        if src.is_file():
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, dst)
            if executable:
                os.chmod(dst, 0o755)
            staged_files.append(dst)

    checksums = []
    manifest_files = {}
    for fpath in sorted(staged_files):
        rel = fpath.relative_to(out_dir).as_posix()
        digest = sha256_file(fpath)
        checksums.append(f"{digest}  {rel}")
        manifest_files[rel] = {"sha256": digest, "bytes": fpath.stat().st_size}

    (out_dir / "SHA256SUMS").write_text("\n".join(checksums) + "\n", encoding="utf-8")
    manifest: dict[str, object] = {
        "schema": 1,
        "kind": "notproton-plugin",
        "name": "dxmt9",
        "version": version if version is not None else "0.1.0",
        "arches": arches_found,
        "groups": groups_found,
        "files": manifest_files,
    }
    if abi_hash is not None:
        manifest["bridge_abi_hash"] = abi_hash
    (out_dir / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    if args.tarball:
        archive = Path(
            shutil.make_archive(
                str(out_dir),
                "gztar",
                root_dir=str(out_dir.parent),
                base_dir=out_dir.name,
            )
        )
        (archive.parent / f"{archive.name}.sha256").write_text(
            f"{sha256_file(archive)}  {archive.name}\n",
            encoding="utf-8",
        )
        print(f"[package-notproton] wrote tarball {archive}")

    if args.zip:
        archive = Path(
            shutil.make_archive(
                str(out_dir),
                "zip",
                root_dir=str(out_dir.parent),
                base_dir=out_dir.name,
            )
        )
        (archive.parent / f"{archive.name}.sha256").write_text(
            f"{sha256_file(archive)}  {archive.name}\n",
            encoding="utf-8",
        )
        print(f"[package-notproton] wrote zip {archive}")

    print(
        f"[package-notproton] assembled {len(manifest_files)} file(s) "
        f"(unix={arches_found['unix']}, bridge_pe={arches_found['bridge_pe']}, "
        f"stage_pe={arches_found['stage_pe']}, groups={groups_found}) -> {out_dir}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
