#!/usr/bin/env python3
"""Tests for ARM64 / ARM64EC / ARM64X / Universal Mach-O packaging and audits."""

from __future__ import annotations

import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT))

from scripts.check import audit_winemetal_install_names
from scripts.tools import link_arm64x, package_app_local


def _darwin_env_without_mingw() -> dict[str, str]:
    env = os.environ.copy()
    parts = [p for p in env.get("PATH", "").split(os.pathsep) if "llvm-mingw" not in p]
    env["PATH"] = os.pathsep.join(parts)
    return env


def _build_dummy_so(
    src: Path,
    out: Path,
    arch: str,
    *,
    deps: list[Path],
    env: dict[str, str],
) -> None:
    cmd = [
        "clang",
        "-arch",
        arch,
        "-shared",
        "-Wl,-install_name,@rpath/winemetal_dxmt9.so",
        *(str(d) for d in deps),
        str(src),
        "-o",
        str(out),
    ]
    subprocess.run(cmd, env=env, check=True)


class Arm64PackagingTests(unittest.TestCase):
    def test_universal_manifest_and_lipo_packaging(self) -> None:
        if sys.platform != "darwin":
            self.skipTest("Universal Mach-O lipo test requires macOS")

        env = _darwin_env_without_mingw()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "so.c"
            src.write_text("int dxmt9_dummy_symbol(void) { return 1; }\n", encoding="utf-8")

            unix_arches = ("x86_64-unix", "aarch64-unix")
            clang_arches = {"x86_64-unix": "x86_64", "aarch64-unix": "arm64"}
            unix_builds: dict[str, Path] = {}
            for uarch in unix_arches:
                bdir = root / f"unix-{uarch}" / "src"
                so_dir = bdir / "winemetal" / "unix"
                so_dir.mkdir(parents=True)
                (bdir.parent / "dxmt9_bridge_ops.generated.h").write_text("abi-v1\n", encoding="utf-8")
                _build_dummy_so(
                    src,
                    so_dir / "winemetal_dxmt9.so",
                    clang_arches[uarch],
                    deps=[],
                    env=env,
                )
                unix_builds[uarch] = bdir

            lanes: list[package_app_local.PeLane] = []
            for name, pe_arch, copy_rt in (
                ("x64", "x86_64-windows", True),
                ("x86", "i386-windows", True),
                ("arm64ec", "arm64ec-windows", True),
                ("arm64x", "arm64x-windows", False),
            ):
                bdir = root / f"pe-{name}" / "src"
                (bdir / "win32").mkdir(parents=True)
                (bdir / "winemetal").mkdir(parents=True)
                (bdir / "win32" / "d3d9.dll").write_bytes(b"d3d9-" + name.encode())
                (bdir / "winemetal" / "winemetal_dxmt9.dll").write_bytes(b"wm-" + name.encode())
                (bdir.parent / "dxmt9_bridge_ops.generated.h").write_text("abi-v1\n", encoding="utf-8")
                lanes.append(
                    package_app_local.PeLane(
                        name=name,
                        pe_arch=pe_arch,
                        package_subdir=name,
                        build_dir=bdir,
                        mingw_bin_dir=root / f"missing-{name}",
                        copy_mingw_runtime=copy_rt,
                    )
                )

            out_dir = root / "dist"
            manifest = package_app_local.build_manifest(
                output_dir=out_dir,
                lanes=lanes,
                unix_build_dir=unix_builds["x86_64-unix"],
                unix_arch="x86_64-unix",
                extra_unix_providers=[("aarch64-unix", unix_builds["aarch64-unix"])],
                universal_unix=True,
            )

            variant_names = {v["name"] for v in manifest["variants"]}
            self.assertEqual(
                variant_names,
                {
                    "x64-on-x86_64-unix",
                    "x86-wow64-on-x86_64-unix",
                    "x86-wow64-on-aarch64-unix",
                    "arm64ec-on-aarch64-unix",
                    "arm64x-on-aarch64-unix",
                },
            )
            self.assertEqual(manifest["schema"], 2)
            self.assertEqual(manifest["d3d9_export_profile"], "windows-d3d9-by-wine-tests")
            self.assertEqual(
                manifest["required_capabilities"],
                {
                    "unixlib_loader": "by-name-v1",
                    "metal_surface_protocol": "wine-surface-unixcall-v1",
                },
            )
            self.assertNotIn("min_wine_unixlib_feature", manifest)
            self.assertIn("universal_unix_provider", manifest)
            univ_so = out_dir / manifest["universal_unix_provider"]["path"]
            self.assertTrue(univ_so.is_file())
            lipo_info = subprocess.check_output(["lipo", "-info", str(univ_so)], text=True)
            self.assertIn("x86_64", lipo_info)
            self.assertIn("arm64", lipo_info)

            # Schema v2 protocol validation must reject unqualified or empty-id protocols.
            for bad_proto in ("legacy-macdrv-symbols", "legacy-macdrv-symbols:", "winehq-owned-layer", "winehq-owned-layer: "):
                with self.assertRaises(ValueError):
                    package_app_local.validate_metal_surface_protocol(bad_proto)
            self.assertEqual(
                package_app_local.validate_metal_surface_protocol("winehq-owned-layer:winehq-11.5"),
                "winehq-owned-layer:winehq-11.5",
            )

    def test_audit_winemetal_install_names_fat_macho(self) -> None:
        if sys.platform != "darwin":
            self.skipTest("Mach-O install-name audit test requires macOS")

        env = _darwin_env_without_mingw()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            stub_src = root / "stub.c"
            stub_src.write_text("int wine_stub(void) { return 0; }\n", encoding="utf-8")
            main_src = root / "main.c"
            main_src.write_text("int wine_stub(void); int main_fn(void) { return wine_stub(); }\n", encoding="utf-8")

            good_slices: list[Path] = []
            bad_slices: list[Path] = []
            for arch in ("x86_64", "arm64"):
                # Good slice: dependency has @rpath/winemac.so install_name
                good_dep = root / f"winemac_good_{arch}.so"
                subprocess.run(
                    ["clang", "-arch", arch, "-shared", "-Wl,-install_name,@rpath/winemac.so", str(stub_src), "-o", str(good_dep)],
                    env=env,
                    check=True,
                )
                good_out = root / f"good_{arch}.so"
                _build_dummy_so(main_src, good_out, arch, deps=[good_dep], env=env)
                good_slices.append(good_out)

                # Bad slice: bare winemac.so install_name
                bad_dep = root / f"winemac_bad_{arch}.so"
                subprocess.run(
                    ["clang", "-arch", arch, "-shared", "-Wl,-install_name,winemac.so", str(stub_src), "-o", str(bad_dep)],
                    env=env,
                    check=True,
                )
                bad_out = root / f"bad_{arch}.so"
                _build_dummy_so(main_src, bad_out, arch, deps=[bad_dep], env=env)
                bad_slices.append(bad_out)

            fat_good = root / "fat_good.so"
            fat_bad = root / "fat_bad.so"
            subprocess.run(["lipo", "-create", *(str(p) for p in good_slices), "-output", str(fat_good)], check=True)
            # Combine one good x86_64 slice + one bad arm64 slice to verify multi-slice inspection catches partial failure.
            subprocess.run(["lipo", "-create", str(good_slices[0]), str(bad_slices[1]), "-output", str(fat_bad)], check=True)

            self.assertEqual(audit_winemetal_install_names.audit_one(fat_good), [])
            failures = audit_winemetal_install_names.audit_one(fat_bad)
            self.assertTrue(any("winemac.so" in msg for msg in failures), msg=failures)

    def test_crossover_builtin_packaging_and_abi_lockstep(self) -> None:
        if sys.platform != "darwin":
            self.skipTest("CrossOver builtin packaging test requires macOS")

        env = _darwin_env_without_mingw()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "so.c"
            src.write_text("int dxmt9_dummy_symbol(void) { return 1; }\n", encoding="utf-8")
            unix_dir = root / "unix-x86_64" / "src"
            so_dir = unix_dir / "winemetal" / "unix"
            so_dir.mkdir(parents=True)
            (unix_dir.parent / "dxmt9_bridge_ops.generated.h").write_text("abi-v1\n", encoding="utf-8")
            _build_dummy_so(src, so_dir / "winemetal_dxmt9.so", "x86_64", deps=[], env=env)

            def make_pe_dir(name: str, abi_text: str) -> Path:
                bdir = root / name / "src"
                (bdir / "win32").mkdir(parents=True)
                (bdir / "winemetal").mkdir(parents=True)
                (bdir / "win32" / "d3d9.dll").write_bytes(b"d3d9-" + name.encode())
                (bdir / "winemetal" / "winemetal_dxmt9.dll").write_bytes(b"wm-" + name.encode())
                (bdir.parent / "dxmt9_bridge_ops.generated.h").write_text(abi_text, encoding="utf-8")
                return bdir

            x64_app = make_pe_dir("pe-x64", "abi-v1\n")
            x86_app = make_pe_dir("pe-x86", "abi-v1\n")
            x64_builtin = make_pe_dir("builtin-x64", "abi-v1\n")
            x86_builtin = make_pe_dir("builtin-x86", "abi-v1\n")
            lanes = [
                package_app_local.PeLane("x64", "x86_64-windows", "x64", x64_app, root / "missing-x64", True),
                package_app_local.PeLane("x86", "i386-windows", "x86", x86_app, root / "missing-x86", True),
            ]
            out_dir = root / "dist"
            manifest = package_app_local.build_manifest(
                output_dir=out_dir,
                lanes=lanes,
                unix_build_dir=unix_dir,
                unix_arch="x86_64-unix",
                builtin_lanes=[("x86_64-windows", x64_builtin), ("i386-windows", x86_builtin)],
            )

            self.assertIn("crossover_builtin", manifest)
            for pe_arch, src_name in (("x86_64-windows", "builtin-x64"), ("i386-windows", "builtin-x86")):
                entries = manifest["crossover_builtin"][pe_arch]
                self.assertEqual(len(entries), 2)
                for entry in entries:
                    artifact_path = out_dir / entry["path"]
                    self.assertTrue(artifact_path.is_file(), msg=entry["path"])
                    self.assertEqual(len(entry["sha256"]), 64)
                self.assertEqual((out_dir / "builtin" / pe_arch / "d3d9.dll").read_bytes(), b"d3d9-" + src_name.encode())
                self.assertEqual(
                    (out_dir / "builtin" / pe_arch / "winemetal_dxmt9.dll").read_bytes(),
                    b"wm-" + src_name.encode(),
                )

            bad_builtin = make_pe_dir("builtin-bad", "abi-v2\n")
            with self.assertRaises(RuntimeError):
                package_app_local.build_manifest(
                    output_dir=root / "dist-bad",
                    lanes=lanes,
                    unix_build_dir=unix_dir,
                    unix_arch="x86_64-unix",
                    builtin_lanes=[("x86_64-windows", x64_builtin), ("i386-windows", bad_builtin)],
                )

    def test_link_arm64x_abi_lockstep_and_real_outputs(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ec_dir = root / "ec"
            a64_dir = root / "arm64"
            ec_dir.mkdir()
            a64_dir.mkdir()
            (ec_dir / "dxmt9_bridge_ops.generated.h").write_text("hash-a\n", encoding="utf-8")
            (a64_dir / "dxmt9_bridge_ops.generated.h").write_text("hash-b\n", encoding="utf-8")
            with self.assertRaises(RuntimeError):
                link_arm64x.verify_bridge_abi_lockstep(ec_dir, a64_dir)

        readobj = Path.home() / "llvm-mingw" / "bin" / "llvm-readobj"
        arm64x_d3d9 = REPO_ROOT / "build-win32-arm64x" / "src" / "win32" / "d3d9.dll"
        arm64x_wm = REPO_ROOT / "build-win32-arm64x" / "src" / "winemetal" / "winemetal_dxmt9.dll"
        if readobj.is_file() and arm64x_d3d9.is_file() and arm64x_wm.is_file():
            link_arm64x.verify_arm64x_dll(readobj, arm64x_d3d9, link_arm64x.D3D9_REQUIRED_EXPORTS)
            link_arm64x.verify_arm64x_dll(readobj, arm64x_wm, link_arm64x.WINEMETAL_REQUIRED_EXPORTS)


if __name__ == "__main__":
    unittest.main()
