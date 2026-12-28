#!/usr/bin/env python3
"""Tests for ARM64 / ARM64EC / ARM64X / Universal Mach-O packaging and audits."""

from __future__ import annotations

import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT))

from scripts.check import audit_winemetal_install_names
from scripts.tools import link_arm64x, package_app_local, stamp_wine_builtin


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

    def test_stamp_wine_builtin_and_validation(self) -> None:
        def make_pe(path: Path, e_lfanew: int = 0x78, pe_sig: bytes = b"PE\x00\x00") -> None:
            buf = bytearray(max(e_lfanew + 0x20, 0x80))
            buf[0:2] = b"MZ"
            struct.pack_into("<I", buf, 0x3C, e_lfanew)
            buf[e_lfanew : e_lfanew + len(pe_sig)] = pe_sig
            path.write_bytes(bytes(buf))

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pe = root / "d3d9.dll"
            make_pe(pe)
            self.assertFalse(stamp_wine_builtin.has_wine_builtin_signature(pe))

            # CLI --check fails before stamping.
            check_fail = subprocess.run(
                [sys.executable, str(REPO_ROOT / "scripts/tools/stamp_wine_builtin.py"), "--check", str(pe)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(check_fail.returncode, 0)

            # Stamping writes exact 32-byte Wine signature, touches stamp, and is idempotent.
            stamp_file = root / "sub" / "d3d9.dll.postproc"
            res = subprocess.run(
                [
                    sys.executable,
                    str(REPO_ROOT / "scripts/tools/stamp_wine_builtin.py"),
                    str(pe),
                    "--stamp",
                    str(stamp_file),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            self.assertTrue(stamp_file.is_file())
            self.assertTrue(stamp_wine_builtin.has_wine_builtin_signature(pe))
            after_first = pe.read_bytes()
            self.assertEqual(after_first[0x40:0x60], b"Wine builtin DLL" + b"\x00" * 16)

            stamp_wine_builtin.stamp_wine_builtin(pe)
            self.assertEqual(pe.read_bytes(), after_first)

            check_ok = subprocess.run(
                [sys.executable, str(REPO_ROOT / "scripts/tools/stamp_wine_builtin.py"), "--check", str(pe)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(check_ok.returncode, 0, msg=check_ok.stderr)

            # Cramped DOS stub (e_lfanew < 0x60) and non-PE inputs must fail closed.
            cramped = root / "cramped.dll"
            make_pe(cramped, e_lfanew=0x50)
            with self.assertRaises(ValueError):
                stamp_wine_builtin.stamp_wine_builtin(cramped)

            not_mz = root / "not_mz.dll"
            not_mz.write_bytes(b"XX" + b"\x00" * 0x100)
            with self.assertRaises(ValueError):
                stamp_wine_builtin.stamp_wine_builtin(not_mz)

            bad_pe = root / "bad_pe.dll"
            make_pe(bad_pe, pe_sig=b"NE\x00\x00")
            with self.assertRaises(ValueError):
                stamp_wine_builtin.stamp_wine_builtin(bad_pe)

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

            arm64_unix_dir = root / "unix-aarch64" / "src"
            arm64_so_dir = arm64_unix_dir / "winemetal" / "unix"
            arm64_so_dir.mkdir(parents=True)
            (arm64_unix_dir.parent / "dxmt9_bridge_ops.generated.h").write_text("abi-v1\n", encoding="utf-8")
            _build_dummy_so(src, arm64_so_dir / "winemetal_dxmt9.so", "arm64", deps=[], env=env)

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
            ec_app = make_pe_dir("pe-arm64ec", "abi-v1\n")
            a64x_app = make_pe_dir("pe-arm64x", "abi-v1\n")
            x64_builtin = make_pe_dir("builtin-x64", "abi-v1\n")
            x86_builtin = make_pe_dir("builtin-x86", "abi-v1\n")
            a64_builtin = make_pe_dir("builtin-arm64x", "abi-v1\n")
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
                extra_unix_providers=[("aarch64-unix", arm64_unix_dir)],
                builtin_lanes=[
                    ("x86_64-windows", x64_builtin),
                    ("i386-windows", x86_builtin),
                    ("aarch64-windows", a64_builtin),
                ],
            )

            self.assertIn("crossover_builtin", manifest)
            for pe_arch, src_name in (
                ("x86_64-windows", "builtin-x64"),
                ("i386-windows", "builtin-x86"),
                ("aarch64-windows", "builtin-arm64x"),
            ):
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
            with self.assertRaises(RuntimeError):
                package_app_local.build_manifest(
                    output_dir=root / "dist-bad-arm64",
                    lanes=lanes,
                    unix_build_dir=unix_dir,
                    unix_arch="x86_64-unix",
                    builtin_lanes=[
                        ("x86_64-windows", x64_builtin),
                        ("aarch64-windows", bad_builtin),
                    ],
                )

            # Verify CLI auto-selection matches packaged unix provider(s).
            pkg_script = str(REPO_ROOT / "scripts/tools/package_app_local.py")
            out_arm64 = root / "cli-arm64"
            res_arm64 = subprocess.run(
                [
                    sys.executable,
                    pkg_script,
                    "--clean",
                    "--arch",
                    "all",
                    "--x64-pe-build-dir",
                    str(x64_app),
                    "--x86-pe-build-dir",
                    str(x86_app),
                    "--arm64ec-pe-build-dir",
                    str(ec_app),
                    "--arm64x-pe-build-dir",
                    str(a64x_app),
                    "--unix-build-dir",
                    str(arm64_unix_dir),
                    "--unix-arch",
                    "aarch64-unix",
                    "--x86-builtin-pe-build-dir",
                    str(x86_builtin),
                    "--aarch64-builtin-pe-build-dir",
                    str(a64_builtin),
                    "--include-crossover-builtin",
                    "--output-dir",
                    str(out_arm64),
                ],
                env=env,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res_arm64.returncode, 0, msg=res_arm64.stderr)
            m_arm64 = json.loads((out_arm64 / "dxmt9-deploy.json").read_text(encoding="utf-8"))
            self.assertEqual(set(m_arm64["crossover_builtin"].keys()), {"i386-windows", "aarch64-windows"})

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

        builtin_d3d9 = REPO_ROOT / "build-win32-arm64x-builtin" / "src" / "win32" / "d3d9.dll"
        builtin_wm = REPO_ROOT / "build-win32-arm64x-builtin" / "src" / "winemetal" / "winemetal_dxmt9.dll"
        if readobj.is_file() and builtin_d3d9.is_file() and builtin_wm.is_file():
            link_arm64x.verify_arm64x_dll(
                readobj,
                builtin_d3d9,
                link_arm64x.D3D9_REQUIRED_EXPORTS,
                require_builtin=True,
                required_imports=("winemetal_dxmt9.dll",),
            )
            link_arm64x.verify_arm64x_dll(
                readobj,
                builtin_wm,
                link_arm64x.WINEMETAL_REQUIRED_EXPORTS,
                require_builtin=True,
            )

    def test_d3d8_packaging_and_require_flag(self) -> None:
        env = _darwin_env_without_mingw()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            unix_dir = root / "unix-x64" / "src"
            (unix_dir / "winemetal" / "unix").mkdir(parents=True)
            (unix_dir / "winemetal" / "unix" / "winemetal_dxmt9.so").write_bytes(b"so-x64")
            (unix_dir.parent / "dxmt9_bridge_ops.generated.h").write_text("abi-v1\n", encoding="utf-8")

            def make_pe_dir(name: str, *, with_d3d8: bool = False) -> Path:
                bdir = root / name / "src"
                (bdir / "win32").mkdir(parents=True)
                (bdir / "winemetal").mkdir(parents=True)
                (bdir / "win32" / "d3d9.dll").write_bytes(b"d3d9-" + name.encode())
                (bdir / "winemetal" / "winemetal_dxmt9.dll").write_bytes(b"wm-" + name.encode())
                if with_d3d8:
                    (bdir / "d3d8").mkdir(parents=True)
                    (bdir / "d3d8" / "d3d8.dll").write_bytes(b"d3d8-" + name.encode())
                (bdir.parent / "dxmt9_bridge_ops.generated.h").write_text("abi-v1\n", encoding="utf-8")
                return bdir

            x86_app_no_d3d8 = make_pe_dir("pe-x86-nod8", with_d3d8=False)
            x86_builtin_no_d3d8 = make_pe_dir("builtin-x86-nod8", with_d3d8=False)
            x86_app = make_pe_dir("pe-x86", with_d3d8=True)
            x86_builtin = make_pe_dir("builtin-x86", with_d3d8=True)

            # Without --require-d3d8, missing d3d8.dll succeeds and omits d3d8_shim.
            m_no = package_app_local.build_manifest(
                output_dir=root / "dist-no",
                lanes=[package_app_local.PeLane("x86", "i386-windows", "x86", x86_app_no_d3d8, root / "missing", True)],
                unix_build_dir=unix_dir,
                unix_arch="x86_64-unix",
                builtin_lanes=[("i386-windows", x86_builtin_no_d3d8)],
            )
            self.assertNotIn("d3d8_shim", m_no)

            # With --require-d3d8, missing d3d8.dll fails closed for both app-local and builtin lanes.
            with self.assertRaises(FileNotFoundError):
                package_app_local.build_manifest(
                    output_dir=root / "dist-fail-app",
                    lanes=[package_app_local.PeLane("x86", "i386-windows", "x86", x86_app_no_d3d8, root / "missing", True)],
                    unix_build_dir=unix_dir,
                    unix_arch="x86_64-unix",
                    require_d3d8=True,
                )
            with self.assertRaises(FileNotFoundError):
                package_app_local.build_manifest(
                    output_dir=root / "dist-fail-builtin",
                    lanes=[package_app_local.PeLane("x86", "i386-windows", "x86", x86_app, root / "missing", True)],
                    unix_build_dir=unix_dir,
                    unix_arch="x86_64-unix",
                    builtin_lanes=[("i386-windows", x86_builtin_no_d3d8)],
                    require_d3d8=True,
                )

            # When present, CLI --require-d3d8 packages both pe/x86/d3d8.dll and builtin/i386-windows/d3d8.dll.
            out_ok = root / "dist-ok"
            res = subprocess.run(
                [
                    sys.executable,
                    str(REPO_ROOT / "scripts/tools/package_app_local.py"),
                    "--clean",
                    "--arch",
                    "x86",
                    "--require-d3d8",
                    "--x86-pe-build-dir",
                    str(x86_app),
                    "--x86-builtin-pe-build-dir",
                    str(x86_builtin),
                    "--unix-build-dir",
                    str(unix_dir),
                    "--unix-arch",
                    "x86_64-unix",
                    "--output-dir",
                    str(out_ok),
                ],
                env=env,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            manifest = json.loads((out_ok / "dxmt9-deploy.json").read_text(encoding="utf-8"))
            self.assertTrue(manifest.get("d3d8_shim"))
            self.assertEqual((out_ok / "pe/x86/d3d8.dll").read_bytes(), b"d3d8-pe-x86")
            self.assertEqual((out_ok / "builtin/i386-windows/d3d8.dll").read_bytes(), b"d3d8-builtin-x86")
            variant_paths = {a["path"] for a in manifest["variants"][0]["artifacts"]}
            self.assertIn("pe/x86/d3d8.dll", variant_paths)
            builtin_paths = {a["path"] for a in manifest["crossover_builtin"]["i386-windows"]}
            self.assertIn("builtin/i386-windows/d3d8.dll", builtin_paths)


if __name__ == "__main__":
    unittest.main()
