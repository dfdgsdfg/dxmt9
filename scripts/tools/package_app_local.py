#!/usr/bin/env python3
from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import subprocess
from dataclasses import dataclass
from pathlib import Path
from typing import Any


REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_X64_PE_BUILD_DIR = REPO_ROOT / "build-win32-x64" / "src"
DEFAULT_X86_PE_BUILD_DIR = REPO_ROOT / "build-win32-x86" / "src"
DEFAULT_X64_BUILTIN_PE_BUILD_DIR = REPO_ROOT / "build-win32-x64-builtin" / "src"
DEFAULT_X86_BUILTIN_PE_BUILD_DIR = REPO_ROOT / "build-win32-x86-builtin" / "src"
DEFAULT_ARM64X_BUILTIN_PE_BUILD_DIR = REPO_ROOT / "build-win32-arm64x-builtin" / "src"
DEFAULT_ARM64EC_PE_BUILD_DIR = REPO_ROOT / "build-win32-arm64ec" / "src"
DEFAULT_ARM64X_PE_BUILD_DIR = REPO_ROOT / "build-win32-arm64x" / "src"
DEFAULT_UNIX_BUILD_DIR = REPO_ROOT / "build-x86_64-builtin" / "src"
DEFAULT_OUTPUT_DIR = REPO_ROOT / "dist" / "dxmt9-app-local"
DEFAULT_X64_MINGW_BIN_DIR = Path.home() / "llvm-mingw" / "x86_64-w64-mingw32" / "bin"
DEFAULT_X86_MINGW_BIN_DIR = Path.home() / "llvm-mingw" / "i686-w64-mingw32" / "bin"
DEFAULT_ARM64EC_MINGW_BIN_DIR = Path.home() / "llvm-mingw" / "arm64ec-w64-mingw32" / "bin"


@dataclass(frozen=True)
class PeLane:
    name: str
    pe_arch: str
    package_subdir: str
    build_dir: Path
    mingw_bin_dir: Path
    copy_mingw_runtime: bool = True


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def binary_contains(path: Path, needle: bytes) -> bool:
    tail = b""
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1024 * 1024), b""):
            data = tail + chunk
            if needle in data:
                return True
            tail = data[-(len(needle) - 1):]
    return False


def copy_required_binary(output_dir: Path, source: Path, target: Path) -> dict[str, str]:
    if not source.is_file():
        raise FileNotFoundError(f"required artifact not found: {source}")
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, target)
    return artifact_record(output_dir, target)


def copy_optional_dependency(output_dir: Path, source: Path, target: Path) -> tuple[str, dict[str, str]] | None:
    if not source.is_file():
        return None
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, target)
    return target.name, artifact_record(output_dir, target)


def bridge_abi_hash(candidates: list[Path]) -> str:
    missing = [path for path in candidates if not path.is_file()]
    if missing:
        formatted = "\n".join(f"  {path}" for path in missing)
        raise FileNotFoundError(f"missing generated bridge ABI headers:\n{formatted}")

    hashes = {path: sha256_file(path) for path in candidates}
    unique = set(hashes.values())
    if len(unique) != 1:
        details = "\n".join(f"  {digest}  {path}" for path, digest in hashes.items())
        raise RuntimeError(f"bridge ABI hash mismatch across build directories:\n{details}")
    return next(iter(unique))


def artifact_record(output_dir: Path, path: Path) -> dict[str, str]:
    return {
        "path": path.relative_to(output_dir).as_posix(),
        "sha256": sha256_file(path),
    }


def package_pe_lane(
    output_dir: Path,
    lane: PeLane,
    *,
    require_d3d8: bool = False,
) -> tuple[list[dict[str, str]], list[str], bool]:
    pe_dir = output_dir / "pe" / lane.package_subdir
    artifacts: list[dict[str, str]] = []
    has_d3d8 = False

    artifacts.append(copy_required_binary(
        output_dir,
        lane.build_dir / "win32" / "d3d9.dll",
        pe_dir / "d3d9.dll",
    ))
    artifacts.append(copy_required_binary(
        output_dir,
        lane.build_dir / "winemetal" / "winemetal_dxmt9.dll",
        pe_dir / "winemetal_dxmt9.dll",
    ))
    if lane.name == "x86":
        d3d8_src = lane.build_dir / "d3d8" / "d3d8.dll"
        if d3d8_src.is_file():
            artifacts.append(copy_required_binary(output_dir, d3d8_src, pe_dir / "d3d8.dll"))
            has_d3d8 = True
        elif require_d3d8:
            raise FileNotFoundError(f"required artifact not found: {d3d8_src}")

    pe_dependencies: list[str] = []
    if lane.copy_mingw_runtime:
        for dep in ("libc++.dll", "libunwind.dll"):
            copied = copy_optional_dependency(output_dir, lane.mingw_bin_dir / dep, pe_dir / dep)
            if copied:
                name, record = copied
                pe_dependencies.append(name)
                artifacts.append(record)

    return artifacts, pe_dependencies, has_d3d8


def package_unix_provider(output_dir: Path, unix_build_dir: Path, unix_arch: str) -> dict[str, str]:
    return copy_required_binary(
        output_dir,
        unix_build_dir / "winemetal" / "unix" / "winemetal_dxmt9.so",
        output_dir / "unix" / unix_arch / "winemetal_dxmt9.so",
    )


def create_universal_unix_provider(
    output_dir: Path,
    packaged_unix_paths: dict[str, Path],
) -> dict[str, str]:
    x64_so = packaged_unix_paths.get("x86_64-unix")
    arm64_so = packaged_unix_paths.get("aarch64-unix")
    if x64_so is None or arm64_so is None:
        raise ValueError(
            "--universal-unix requires both x86_64-unix and aarch64-unix winemetal_dxmt9.so"
        )
    target = output_dir / "unix" / "universal" / "winemetal_dxmt9.so"
    target.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        ["lipo", "-create", str(x64_so), str(arm64_so), "-output", str(target)],
        check=True,
    )
    return artifact_record(output_dir, target)


def variant_name(lane: PeLane, unix_arch: str) -> str:
    if lane.name == "x86" and (unix_arch.startswith("x86_64-") or unix_arch.startswith("aarch64-")):
        return f"x86-wow64-on-{unix_arch}"
    return f"{lane.package_subdir}-on-{unix_arch}"


def lane_pairs_with_unix(lane: PeLane, unix_arch: str) -> bool:
    if lane.name == "x86":
        return True
    if lane.name == "x64":
        return unix_arch.startswith("x86_64-")
    if lane.name in ("arm64ec", "arm64x"):
        return unix_arch.startswith("aarch64-")
    return False


def validate_metal_surface_protocol(protocol: str) -> str:
    if protocol in ("wine-surface-unixcall-v1", "extescape-v1"):
        return protocol
    for prefix in ("legacy-macdrv-symbols:", "winehq-owned-layer:"):
        if protocol.startswith(prefix):
            runtime_id = protocol[len(prefix):].strip()
            if runtime_id:
                return protocol
            raise ValueError(f"metal_surface_protocol requires a non-empty <runtime-id>: {protocol!r}")
    raise ValueError(
        f"unsupported or unqualified metal_surface_protocol: {protocol!r} "
        "(expected wine-surface-unixcall-v1, extescape-v1, "
        "legacy-macdrv-symbols:<runtime-id>, or winehq-owned-layer:<runtime-id>)"
    )


def package_builtin_pe_lane(
    output_dir: Path,
    pe_arch: str,
    build_dir: Path,
    *,
    require_d3d8: bool = False,
) -> tuple[list[dict[str, str]], bool]:
    dest_dir = output_dir / "builtin" / pe_arch
    has_d3d8 = False
    artifacts = [
        copy_required_binary(
            output_dir,
            build_dir / "win32" / "d3d9.dll",
            dest_dir / "d3d9.dll",
        ),
        copy_required_binary(
            output_dir,
            build_dir / "winemetal" / "winemetal_dxmt9.dll",
            dest_dir / "winemetal_dxmt9.dll",
        ),
    ]
    if pe_arch == "i386-windows":
        d3d8_src = build_dir / "d3d8" / "d3d8.dll"
        if d3d8_src.is_file():
            artifacts.append(copy_required_binary(output_dir, d3d8_src, dest_dir / "d3d8.dll"))
            has_d3d8 = True
        elif require_d3d8:
            raise FileNotFoundError(f"required artifact not found: {d3d8_src}")
    return artifacts, has_d3d8


def build_manifest(
    output_dir: Path,
    lanes: list[PeLane],
    unix_build_dir: Path,
    unix_arch: str,
    version: str = "0.1.0",
    extra_unix_providers: list[tuple[str, Path]] | None = None,
    universal_unix: bool = False,
    metal_surface_protocol: str = "wine-surface-unixcall-v1",
    builtin_lanes: list[tuple[str, Path]] | None = None,
    require_d3d8: bool = False,
) -> dict[str, Any]:
    validated_protocol = validate_metal_surface_protocol(metal_surface_protocol)
    unix_providers: list[tuple[str, Path]] = [(unix_arch, unix_build_dir)]
    seen_arches = {unix_arch}
    for extra_arch, extra_dir in extra_unix_providers or ():
        if extra_arch not in seen_arches:
            seen_arches.add(extra_arch)
            unix_providers.append((extra_arch, extra_dir))

    abi_hash = bridge_abi_hash([
        lane.build_dir.parent / "dxmt9_bridge_ops.generated.h" for lane in lanes
    ] + [
        provider_dir.parent / "dxmt9_bridge_ops.generated.h"
        for _, provider_dir in unix_providers
    ] + [
        builtin_dir.parent / "dxmt9_bridge_ops.generated.h"
        for _, builtin_dir in (builtin_lanes or ())
    ])

    unix_artifacts: dict[str, dict[str, str]] = {}
    packaged_unix_paths: dict[str, Path] = {}
    for provider_arch, provider_dir in unix_providers:
        artifact = package_unix_provider(output_dir, provider_dir, provider_arch)
        unix_artifacts[provider_arch] = artifact
        packaged_unix_paths[provider_arch] = output_dir / artifact["path"]

    universal_artifact: dict[str, str] | None = None
    if universal_unix:
        universal_artifact = create_universal_unix_provider(output_dir, packaged_unix_paths)

    packaged_pe_lanes: list[tuple[PeLane, list[dict[str, str]], list[str]]] = []
    has_d3d8 = False
    for lane in lanes:
        pe_artifacts, pe_dependencies, lane_has_d3d8 = package_pe_lane(
            output_dir,
            lane,
            require_d3d8=require_d3d8,
        )
        packaged_pe_lanes.append((lane, pe_artifacts, pe_dependencies))
        has_d3d8 = has_d3d8 or lane_has_d3d8

    variants: list[dict[str, Any]] = []
    for lane, pe_artifacts, pe_dependencies in packaged_pe_lanes:
        for provider_arch, unix_artifact in unix_artifacts.items():
            if not lane_pairs_with_unix(lane, provider_arch):
                continue
            variants.append({
                "name": variant_name(lane, provider_arch),
                "pe_arch": lane.pe_arch,
                "unix_arch": provider_arch,
                "artifacts": pe_artifacts + [unix_artifact],
                "pe_dependencies": pe_dependencies,
                "unix_dependencies": [
                    {"name": "winemac.so", "source": "wine-runtime"},
                    {"name": "ntdll.so", "source": "wine-runtime"},
                ],
            })

    manifest: dict[str, Any] = {
        "schema": 2,
        "mode": "app-local",
        "version": version,
        "bridge_abi_hash": abi_hash,
        "provider_schema": "dxmt9-winemetal-v1",
        "required_capabilities": {
            "unixlib_loader": "by-name-v1",
            "metal_surface_protocol": validated_protocol,
        },
        "d3d9_export_profile": "windows-d3d9-by-wine-tests",
        "has_wow64_unix_call_table": any(
            binary_contains(path, b"__wine_unix_call_wow64_funcs")
            for path in packaged_unix_paths.values()
        ),
        "variants": variants,
    }
    if universal_artifact is not None:
        manifest["universal_unix_provider"] = universal_artifact
    if builtin_lanes:
        crossover_builtin: dict[str, list[dict[str, str]]] = {}
        for pe_arch, builtin_dir in builtin_lanes:
            builtin_artifacts, builtin_has_d3d8 = package_builtin_pe_lane(
                output_dir,
                pe_arch,
                builtin_dir,
                require_d3d8=require_d3d8,
            )
            crossover_builtin[pe_arch] = builtin_artifacts
            has_d3d8 = has_d3d8 or builtin_has_d3d8
        manifest["crossover_builtin"] = crossover_builtin
    if has_d3d8:
        manifest["d3d8_shim"] = True
    return manifest


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Package dxmt9 native app-local deployment artifacts.",
    )
    parser.add_argument("--output-dir", type=Path, default=DEFAULT_OUTPUT_DIR)
    parser.add_argument("--x64-pe-build-dir", type=Path, default=DEFAULT_X64_PE_BUILD_DIR)
    parser.add_argument("--x86-pe-build-dir", type=Path, default=DEFAULT_X86_PE_BUILD_DIR)
    parser.add_argument("--x64-builtin-pe-build-dir", type=Path, default=None)
    parser.add_argument("--x86-builtin-pe-build-dir", type=Path, default=None)
    parser.add_argument("--aarch64-builtin-pe-build-dir", type=Path, default=None)
    parser.add_argument(
        "--include-crossover-builtin",
        action="store_true",
        help=(
            "Include builtin/{x86_64-windows,i386-windows,aarch64-windows} DLLs "
            "matching the packaged unix providers for install.sh --crossover."
        ),
    )
    parser.add_argument("--arm64ec-pe-build-dir", type=Path, default=DEFAULT_ARM64EC_PE_BUILD_DIR)
    parser.add_argument("--arm64x-pe-build-dir", type=Path, default=DEFAULT_ARM64X_PE_BUILD_DIR)
    parser.add_argument("--unix-build-dir", type=Path, default=DEFAULT_UNIX_BUILD_DIR)
    parser.add_argument("--arm64-unix-build-dir", type=Path, default=None)
    parser.add_argument("--x64-mingw-bin-dir", type=Path, default=DEFAULT_X64_MINGW_BIN_DIR)
    parser.add_argument("--x86-mingw-bin-dir", type=Path, default=DEFAULT_X86_MINGW_BIN_DIR)
    parser.add_argument("--arm64ec-mingw-bin-dir", type=Path, default=DEFAULT_ARM64EC_MINGW_BIN_DIR)
    parser.add_argument("--unix-arch", default="x86_64-unix")
    parser.add_argument(
        "--universal-unix",
        action="store_true",
        help="Combine x86_64-unix and aarch64-unix providers into unix/universal/winemetal_dxmt9.so via lipo.",
    )
    parser.add_argument(
        "--arch",
        choices=("x64", "x86", "both", "arm64ec", "arm64x", "all"),
        default="both",
        help="PE architecture variants to package.",
    )
    parser.add_argument(
        "--version",
        default="0.1.0",
        help="Version string recorded in dxmt9-deploy.json.",
    )
    parser.add_argument(
        "--metal-surface-protocol",
        default="wine-surface-unixcall-v1",
        help=(
            "Required Metal surface protocol recorded in required_capabilities "
            "(wine-surface-unixcall-v1, extescape-v1, legacy-macdrv-symbols:<runtime-id>, "
            "or winehq-owned-layer:<runtime-id>)."
        ),
    )
    parser.add_argument(
        "--require-d3d8",
        action="store_true",
        help="Fail packaging if 32-bit x86/i386-windows d3d8.dll is missing from its build directory.",
    )
    parser.add_argument("--clean", action="store_true", help="Remove output directory first.")
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    output_dir = args.output_dir.resolve()
    if args.clean and output_dir.exists():
        shutil.rmtree(output_dir)
    output_dir.mkdir(parents=True, exist_ok=True)

    lanes: list[PeLane] = []
    if args.arch in ("x64", "both", "all"):
        lanes.append(PeLane(
            name="x64",
            pe_arch="x86_64-windows",
            package_subdir="x64",
            build_dir=args.x64_pe_build_dir.resolve(),
            mingw_bin_dir=args.x64_mingw_bin_dir.resolve(),
        ))
    if args.arch in ("x86", "both", "all"):
        lanes.append(PeLane(
            name="x86",
            pe_arch="i386-windows",
            package_subdir="x86",
            build_dir=args.x86_pe_build_dir.resolve(),
            mingw_bin_dir=args.x86_mingw_bin_dir.resolve(),
        ))
    if args.arch in ("arm64ec", "all"):
        lanes.append(PeLane(
            name="arm64ec",
            pe_arch="arm64ec-windows",
            package_subdir="arm64ec",
            build_dir=args.arm64ec_pe_build_dir.resolve(),
            mingw_bin_dir=args.arm64ec_mingw_bin_dir.resolve(),
        ))
    if args.arch in ("arm64x", "all"):
        lanes.append(PeLane(
            name="arm64x",
            pe_arch="arm64x-windows",
            package_subdir="arm64x",
            build_dir=args.arm64x_pe_build_dir.resolve(),
            mingw_bin_dir=args.arm64ec_mingw_bin_dir.resolve(),
            copy_mingw_runtime=False,
        ))

    extra_unix_providers: list[tuple[str, Path]] = []
    if args.arm64_unix_build_dir is not None:
        extra_unix_providers.append(("aarch64-unix", args.arm64_unix_build_dir.resolve()))

    has_x64_unix = args.unix_arch == "x86_64-unix"
    has_arm64_unix = (args.unix_arch == "aarch64-unix") or (args.arm64_unix_build_dir is not None)
    builtin_lanes: list[tuple[str, Path]] = []
    x64_builtin_dir = args.x64_builtin_pe_build_dir
    x86_builtin_dir = args.x86_builtin_pe_build_dir
    aarch64_builtin_dir = args.aarch64_builtin_pe_build_dir
    if args.include_crossover_builtin:
        if x64_builtin_dir is None and has_x64_unix:
            x64_builtin_dir = DEFAULT_X64_BUILTIN_PE_BUILD_DIR
        if x86_builtin_dir is None:
            x86_builtin_dir = DEFAULT_X86_BUILTIN_PE_BUILD_DIR
        if aarch64_builtin_dir is None and has_arm64_unix:
            aarch64_builtin_dir = DEFAULT_ARM64X_BUILTIN_PE_BUILD_DIR
    if x64_builtin_dir is not None:
        builtin_lanes.append(("x86_64-windows", x64_builtin_dir.resolve()))
    if x86_builtin_dir is not None:
        builtin_lanes.append(("i386-windows", x86_builtin_dir.resolve()))
    if aarch64_builtin_dir is not None:
        builtin_lanes.append(("aarch64-windows", aarch64_builtin_dir.resolve()))

    manifest = build_manifest(
        output_dir=output_dir,
        lanes=lanes,
        unix_build_dir=args.unix_build_dir.resolve(),
        unix_arch=args.unix_arch,
        version=args.version,
        extra_unix_providers=extra_unix_providers,
        universal_unix=args.universal_unix,
        metal_surface_protocol=args.metal_surface_protocol,
        builtin_lanes=builtin_lanes,
        require_d3d8=args.require_d3d8,
    )
    packaging_dir = REPO_ROOT / "packaging"
    for bundle_name in ("dxmt9.conf", "README.txt", "install.sh"):
        src = packaging_dir / bundle_name
        if src.is_file():
            shutil.copy2(src, output_dir / bundle_name)
    notproton_dir = packaging_dir / "notproton"
    for conf_name in ("dxmt9.conf", "dxmt9-bridge.conf"):
        src = notproton_dir / conf_name
        if src.is_file():
            dst = output_dir / "notproton" / conf_name
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, dst)
    manifest_path = output_dir / "dxmt9-deploy.json"
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"wrote {manifest_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
