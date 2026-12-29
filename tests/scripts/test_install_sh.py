#!/usr/bin/env python3
from __future__ import annotations

import os
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
INSTALL_SH = REPO_ROOT / "packaging" / "install.sh"


def make_synthetic_pe(path: Path, is_64bit: bool, machine: int = 0) -> None:
    buf = bytearray(0x120)
    buf[0:2] = b"MZ"
    pe_offset = 0x80
    struct.pack_into("<I", buf, 0x3C, pe_offset)
    buf[pe_offset : pe_offset + 4] = b"PE\x00\x00"
    struct.pack_into("<H", buf, pe_offset + 4, machine)
    magic = 0x020B if is_64bit else 0x010B
    struct.pack_into("<H", buf, pe_offset + 24, magic)
    path.write_bytes(bytes(buf))


def build_bundle(
    root: Path,
    *,
    include_arm64: bool = False,
    include_universal: bool = False,
    include_crossover_builtin: bool = False,
    include_d3d8: bool = False,
) -> Path:
    bundle = root / "bundle"
    pe_arches = ("x64", "x86", "arm64ec", "arm64x") if include_arm64 else ("x64", "x86")
    for arch in pe_arches:
        pe_dir = bundle / "pe" / arch
        pe_dir.mkdir(parents=True, exist_ok=True)
        (pe_dir / "d3d9.dll").write_text(f"dxmt9-d3d9-{arch}", encoding="utf-8")
        (pe_dir / "winemetal_dxmt9.dll").write_text(f"dxmt9-wm-{arch}", encoding="utf-8")
        if include_d3d8 and arch == "x86":
            (pe_dir / "d3d8.dll").write_text("dxmt9-d3d8-x86", encoding="utf-8")
        if arch != "arm64x":
            (pe_dir / "libc++.dll").write_text(f"dxmt9-libcxx-{arch}", encoding="utf-8")
            (pe_dir / "libunwind.dll").write_text(f"dxmt9-unwind-{arch}", encoding="utf-8")
    if include_crossover_builtin:
        builtin_arches = ("x86_64-windows", "i386-windows", "aarch64-windows") if include_arm64 else ("x86_64-windows", "i386-windows")
        for wine_arch in builtin_arches:
            bdir = bundle / "builtin" / wine_arch
            bdir.mkdir(parents=True, exist_ok=True)
            (bdir / "d3d9.dll").write_text(f"dxmt9-builtin-d3d9-{wine_arch}", encoding="utf-8")
            (bdir / "winemetal_dxmt9.dll").write_text(f"dxmt9-builtin-wm-{wine_arch}", encoding="utf-8")
            if include_d3d8 and wine_arch == "i386-windows":
                (bdir / "d3d8.dll").write_text("dxmt9-builtin-d3d8-i386-windows", encoding="utf-8")
    unix_dir = bundle / "unix" / "x86_64-unix"
    unix_dir.mkdir(parents=True, exist_ok=True)
    (unix_dir / "winemetal_dxmt9.so").write_text("dxmt9-unix-x86_64", encoding="utf-8")
    if include_arm64:
        arm64_unix = bundle / "unix" / "aarch64-unix"
        arm64_unix.mkdir(parents=True, exist_ok=True)
        (arm64_unix / "winemetal_dxmt9.so").write_text("dxmt9-unix-aarch64", encoding="utf-8")
    if include_universal:
        univ_unix = bundle / "unix" / "universal"
        univ_unix.mkdir(parents=True, exist_ok=True)
        (univ_unix / "winemetal_dxmt9.so").write_text("dxmt9-unix-universal", encoding="utf-8")
    shutil.copy2(INSTALL_SH, bundle / "install.sh")
    return bundle


class InstallShTests(unittest.TestCase):
    def test_auto_detect_x64_backup_and_uninstall_safety(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle = build_bundle(root)
            game = root / "GameDir"
            game.mkdir()
            make_synthetic_pe(game / "Game.exe", is_64bit=True)
            (game / "d3d9.dll").write_text("existing-d3d9", encoding="utf-8")
            (game / "winemetal.dll").write_text("upstream-dxmt-dll", encoding="utf-8")
            (game / "winemetal.so").write_text("upstream-dxmt-so", encoding="utf-8")

            # Must refuse overwrite without --backup.
            fail_res = subprocess.run(
                [str(bundle / "install.sh"), str(game)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(fail_res.returncode, 0)
            self.assertEqual((game / "d3d9.dll").read_text(encoding="utf-8"), "existing-d3d9")

            # With --backup, must detect x64, back up existing d3d9.dll, and install x64.
            ok_res = subprocess.run(
                [str(bundle / "install.sh"), str(game), "--backup"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(ok_res.returncode, 0, msg=ok_res.stderr)
            self.assertEqual((game / "d3d9.dll").read_text(encoding="utf-8"), "dxmt9-d3d9-x64")
            self.assertEqual((game / "d3d9.dll.dxmt9-bak").read_text(encoding="utf-8"), "existing-d3d9")
            self.assertEqual((game / "winemetal_dxmt9.so").read_text(encoding="utf-8"), "dxmt9-unix-x86_64")

            # --uninstall must restore backup and never touch upstream winemetal.dll/so.
            un_res = subprocess.run(
                [str(bundle / "install.sh"), str(game), "--uninstall"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(un_res.returncode, 0, msg=un_res.stderr)
            self.assertEqual((game / "d3d9.dll").read_text(encoding="utf-8"), "existing-d3d9")
            self.assertFalse((game / "winemetal_dxmt9.dll").exists())
            self.assertFalse((game / "winemetal_dxmt9.so").exists())
            self.assertEqual((game / "winemetal.dll").read_text(encoding="utf-8"), "upstream-dxmt-dll")
            self.assertEqual((game / "winemetal.so").read_text(encoding="utf-8"), "upstream-dxmt-so")

    def test_auto_detect_x86_and_mixed_arch_rejection(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle = build_bundle(root)
            game = root / "Game32"
            game.mkdir()
            make_synthetic_pe(game / "Game32.exe", is_64bit=False)

            ok_res = subprocess.run(
                [str(bundle / "install.sh"), str(game)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(ok_res.returncode, 0, msg=ok_res.stderr)
            self.assertEqual((game / "d3d9.dll").read_text(encoding="utf-8"), "dxmt9-d3d9-x86")

            # Mixed x86 + x64 exe in same dir must fail --arch auto cleanly.
            make_synthetic_pe(game / "Helper64.exe", is_64bit=True)
            mixed_res = subprocess.run(
                [str(bundle / "install.sh"), str(game), "--backup"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(mixed_res.returncode, 0)

    def test_clear_cache_selective(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle = build_bundle(root)
            cache = root / "SharedCache"
            cache.mkdir()
            a1 = cache / "dxmt9-shaders-v21.apple_m1.metallib-archive"
            a2 = cache / "dxmt9-shaders-v21.apple_m1.metallib-archive.delta.0"
            keep = cache / "other-app-cache.bin"
            a1.write_bytes(b"12345")
            a2.write_bytes(b"678")
            keep.write_bytes(b"keep")

            env = os.environ.copy()
            env["DXMT9_CACHE_DIR"] = str(cache)
            res = subprocess.run(
                [str(bundle / "install.sh"), "--clear-cache"],
                env=env,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            self.assertFalse(a1.exists())
            self.assertFalse(a2.exists())
            self.assertTrue(keep.exists())
            self.assertIn("2 dxmt9 shader cache file(s)", res.stdout)

    def test_arm64_wine_arch_and_arm64x_arm64ec_lanes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle = build_bundle(root, include_arm64=True, include_universal=True)

            # 1) Explicit --arch arm64x selects statically linked arm64x PE + universal .so.
            game_arm64x = root / "GameArm64X"
            game_arm64x.mkdir()
            res = subprocess.run(
                [str(bundle / "install.sh"), str(game_arm64x), "--arch", "arm64x"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            self.assertEqual((game_arm64x / "d3d9.dll").read_text(encoding="utf-8"), "dxmt9-d3d9-arm64x")
            self.assertEqual((game_arm64x / "winemetal_dxmt9.so").read_text(encoding="utf-8"), "dxmt9-unix-universal")
            self.assertFalse((game_arm64x / "libc++.dll").exists())

            # 2) Explicit --arch arm64ec works and uninstall removes cleanly.
            game_ec = root / "GameEC"
            game_ec.mkdir()
            res = subprocess.run(
                [str(bundle / "install.sh"), str(game_ec), "--arch", "arm64ec"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            self.assertEqual((game_ec / "d3d9.dll").read_text(encoding="utf-8"), "dxmt9-d3d9-arm64ec")
            self.assertTrue((game_ec / "libc++.dll").exists())

            # 3) x64 .exe with --wine-arch arm64 remaps to arm64x and picks universal .so.
            game_fex = root / "GameFEX"
            game_fex.mkdir()
            make_synthetic_pe(game_fex / "Game64.exe", is_64bit=True, machine=0x8664)
            res = subprocess.run(
                [str(bundle / "install.sh"), str(game_fex), "--wine-arch", "arm64"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            self.assertEqual((game_fex / "d3d9.dll").read_text(encoding="utf-8"), "dxmt9-d3d9-arm64x")
            self.assertEqual((game_fex / "winemetal_dxmt9.so").read_text(encoding="utf-8"), "dxmt9-unix-universal")

            # 4) Native ARM64 (0xAA64) and ARM64X (0xA64E) PE auto-detection without flags.
            for idx, mach in enumerate((0xAA64, 0xA64E)):
                native_dir = root / f"Native{idx}"
                native_dir.mkdir()
                make_synthetic_pe(native_dir / "Native.exe", is_64bit=True, machine=mach)
                res = subprocess.run(
                    [str(bundle / "install.sh"), str(native_dir)],
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(res.returncode, 0, msg=res.stderr)
                self.assertEqual((native_dir / "d3d9.dll").read_text(encoding="utf-8"), "dxmt9-d3d9-arm64x")

    def test_legacy_unqualified_provenance_cleanup_preserves_upstream(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle = build_bundle(root)
            game = root / "GameLegacy"
            game.mkdir()
            make_synthetic_pe(game / "Game64.exe", is_64bit=True)
            # Legacy dxmt9-owned winemetal.dll vs upstream DXMT winemetal.so.
            (game / "winemetal.dll").write_bytes(b"MZ...dxmt9_winemetal_unix_call...dxmt9")
            (game / "winemetal.so").write_bytes(b"MachO...WMTCreateMetalDevice...upstream-dxmt")

            res = subprocess.run(
                [str(bundle / "install.sh"), str(game), "--cleanup-legacy-dxmt9"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            self.assertFalse((game / "winemetal.dll").exists())
            self.assertTrue((game / "winemetal.so").exists())
            self.assertIn("upstream-dxmt", (game / "winemetal.so").read_text(encoding="utf-8"))
            self.assertTrue((game / "winemetal_dxmt9.dll").exists())
            self.assertTrue((game / "winemetal_dxmt9.so").exists())

    def _make_stub_wine(self, root: Path, log_path: Path, query_exists: bool) -> Path:
        wine_bin = root / "stub_wine"
        exit_code = "0" if query_exists else "1"
        wine_bin.write_text(
            "#!/bin/sh\n"
            f'printf "%s\\n" "$*" >> "{log_path}"\n'
            'if [ "$1" = "reg" ] && [ "$2" = "query" ]; then\n'
            f"  exit {exit_code}\n"
            "fi\n"
            "exit 0\n",
            encoding="utf-8",
        )
        wine_bin.chmod(0o755)
        return wine_bin

    def _make_prefix(self, path: Path, emu_dll: str | None) -> Path:
        path.mkdir(parents=True, exist_ok=True)
        content = "WINE REGISTRY Version 2\n"
        if emu_dll is not None:
            content += f'\n[Software\\\\Microsoft\\\\Wow64\\\\x86] 1700000000\n@="{emu_dll}"\n'
        (path / "system.reg").write_text(content, encoding="utf-8")
        return path

    def test_wine_prefix_fex_auto_sets_x87_reduced_precision(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle = build_bundle(root)
            game = root / "GameFexAuto"
            game.mkdir()
            make_synthetic_pe(game / "Game32.exe", is_64bit=False)
            prefix = self._make_prefix(root / "prefix", "libwow64fex.dll")
            log_path = root / "wine.log"
            wine_bin = self._make_stub_wine(root, log_path, query_exists=False)

            res = subprocess.run(
                [
                    str(bundle / "install.sh"),
                    str(game),
                    "--wine-prefix",
                    str(prefix),
                    "--wine-bin",
                    str(wine_bin),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            calls = log_path.read_text(encoding="utf-8").splitlines()
            self.assertTrue(any("RetinaMode" in c and "/d N" in c for c in calls), msg=calls)
            self.assertTrue(any("reg query" in c and "FEX_X87REDUCEDPRECISION" in c for c in calls), msg=calls)
            self.assertTrue(
                any("reg add" in c and "FEX_X87REDUCEDPRECISION" in c and "/d 1" in c for c in calls),
                msg=calls,
            )

    def test_wine_prefix_xtajit_fex_auto_sets_and_preserves(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle = build_bundle(root)

            # Case 1: FEX-backed system32/xtajit.dll marker.
            game1 = root / "GameXtaFex1"
            game1.mkdir()
            make_synthetic_pe(game1 / "Game32.exe", is_64bit=False)
            prefix1 = self._make_prefix(root / "prefix_xta_fex", "xtajit.dll")
            sys32 = prefix1 / "drive_c" / "windows" / "system32"
            sys32.mkdir(parents=True)
            (sys32 / "xtajit.dll").write_bytes(b"MZ...\x00FEX_X87REDUCEDPRECISION\x00")
            log1 = root / "wine1.log"
            wine1 = self._make_stub_wine(root, log1, query_exists=False)
            res1 = subprocess.run(
                [
                    str(bundle / "install.sh"),
                    str(game1),
                    "--wine-prefix",
                    str(prefix1),
                    "--wine-bin",
                    str(wine1),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res1.returncode, 0, msg=res1.stderr)
            calls1 = log1.read_text(encoding="utf-8").splitlines()
            self.assertTrue(
                any("reg add" in c and "FEX_X87REDUCEDPRECISION" in c and "/d 1" in c for c in calls1),
                msg=calls1,
            )

            # Existing registry value must be preserved in auto mode.
            log1p = root / "wine1p.log"
            wine1p = self._make_stub_wine(root, log1p, query_exists=True)
            res1p = subprocess.run(
                [
                    str(bundle / "install.sh"),
                    str(game1),
                    "--backup",
                    "--wine-prefix",
                    str(prefix1),
                    "--wine-bin",
                    str(wine1p),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res1p.returncode, 0, msg=res1p.stderr)
            calls1p = log1p.read_text(encoding="utf-8").splitlines()
            self.assertTrue(any("reg query" in c and "FEX_X87REDUCEDPRECISION" in c for c in calls1p), msg=calls1p)
            self.assertFalse(any("reg add" in c and "FEX_X87REDUCEDPRECISION" in c for c in calls1p), msg=calls1p)

            # Case 2: CrossOver-style libwow64fex.so relative to --wine-bin.
            game2 = root / "GameXtaFex2"
            game2.mkdir()
            make_synthetic_pe(game2 / "Game32.exe", is_64bit=False)
            prefix2 = self._make_prefix(root / "prefix_xta_so", "xtajit.dll")
            cx_like = root / "cx_wine"
            (cx_like / "bin").mkdir(parents=True)
            (cx_like / "lib" / "wine" / "aarch64-unix").mkdir(parents=True)
            (cx_like / "lib" / "wine" / "aarch64-unix" / "libwow64fex.so").write_bytes(b"fex-so")
            log2 = root / "wine2.log"
            wine2 = self._make_stub_wine(cx_like / "bin", log2, query_exists=False)
            res2 = subprocess.run(
                [
                    str(bundle / "install.sh"),
                    str(game2),
                    "--wine-prefix",
                    str(prefix2),
                    "--wine-bin",
                    str(wine2),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res2.returncode, 0, msg=res2.stderr)
            calls2 = log2.read_text(encoding="utf-8").splitlines()
            self.assertTrue(
                any("reg add" in c and "FEX_X87REDUCEDPRECISION" in c and "/d 1" in c for c in calls2),
                msg=calls2,
            )

    def test_wine_prefix_fex_auto_preserves_existing_value(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle = build_bundle(root)
            game = root / "GameFexPreserve"
            game.mkdir()
            make_synthetic_pe(game / "Game32.exe", is_64bit=False)
            prefix = self._make_prefix(root / "prefix", "libwow64fex.dll")
            log_path = root / "wine.log"
            wine_bin = self._make_stub_wine(root, log_path, query_exists=True)

            res = subprocess.run(
                [
                    str(bundle / "install.sh"),
                    str(game),
                    "--wine-prefix",
                    str(prefix),
                    "--wine-bin",
                    str(wine_bin),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            calls = log_path.read_text(encoding="utf-8").splitlines()
            self.assertTrue(any("reg query" in c and "FEX_X87REDUCEDPRECISION" in c for c in calls), msg=calls)
            self.assertFalse(any("reg add" in c and "FEX_X87REDUCEDPRECISION" in c for c in calls), msg=calls)

    def test_wine_prefix_non_fex_skips_x87_and_explicit_flags(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle = build_bundle(root)
            game = root / "GameNonFex"
            game.mkdir()
            make_synthetic_pe(game / "Game32.exe", is_64bit=False)
            prefix = self._make_prefix(root / "prefix_xtajit", "xtajit.dll")
            fex_prefix = self._make_prefix(root / "prefix_fex", "libwow64fex.dll")

            # 1) --fex-x87 without --wine-prefix must fail with exit 2.
            no_prefix_res = subprocess.run(
                [str(bundle / "install.sh"), str(game), "--fex-x87", "on", "--backup"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(no_prefix_res.returncode, 2, msg=no_prefix_res.stderr)

            # 2) Non-FEX prefix with auto skips FEX_X87REDUCEDPRECISION.
            log1 = root / "wine1.log"
            wine1 = self._make_stub_wine(root, log1, query_exists=False)
            res1 = subprocess.run(
                [
                    str(bundle / "install.sh"),
                    str(game),
                    "--backup",
                    "--wine-prefix",
                    str(prefix),
                    "--wine-bin",
                    str(wine1),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res1.returncode, 0, msg=res1.stderr)
            calls1 = log1.read_text(encoding="utf-8").splitlines()
            self.assertFalse(any("FEX_X87REDUCEDPRECISION" in c for c in calls1), msg=calls1)

            # 3) --fex-x87 on forces FEX_X87REDUCEDPRECISION=1 even on non-FEX prefix.
            log2 = root / "wine2.log"
            wine2 = self._make_stub_wine(root, log2, query_exists=True)
            res2 = subprocess.run(
                [
                    str(bundle / "install.sh"),
                    str(game),
                    "--backup",
                    "--wine-prefix",
                    str(prefix),
                    "--fex-x87",
                    "on",
                    "--wine-bin",
                    str(wine2),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res2.returncode, 0, msg=res2.stderr)
            calls2 = log2.read_text(encoding="utf-8").splitlines()
            self.assertTrue(
                any("reg add" in c and "FEX_X87REDUCEDPRECISION" in c and "/d 1" in c for c in calls2),
                msg=calls2,
            )

            # 4) --fex-x87 off skips even on libwow64fex.dll prefix.
            log3 = root / "wine3.log"
            wine3 = self._make_stub_wine(root, log3, query_exists=False)
            res3 = subprocess.run(
                [
                    str(bundle / "install.sh"),
                    str(game),
                    "--backup",
                    "--wine-prefix",
                    str(fex_prefix),
                    "--fex-x87",
                    "off",
                    "--wine-bin",
                    str(wine3),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res3.returncode, 0, msg=res3.stderr)
            calls3 = log3.read_text(encoding="utf-8").splitlines()
            self.assertFalse(any("FEX_X87REDUCEDPRECISION" in c for c in calls3), msg=calls3)

    def test_crossover_bottle_overlay_install_reinstall_and_uninstall(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle = build_bundle(root, include_crossover_builtin=True)
            overlay_root = root / "overlays"

            # Mock unmodified CrossOver.app tree.
            cx_root = root / "CrossOver.app" / "Contents" / "SharedSupport" / "CrossOver"
            (cx_root / "bin").mkdir(parents=True)
            (cx_root / "bin" / "wineloader").write_text("cx-wineloader", encoding="utf-8")
            (cx_root / "bin" / "wineserver").write_text("cx-wineserver", encoding="utf-8")
            (cx_root / "etc").mkdir(parents=True)
            (cx_root / "etc" / "CrossOver.conf").write_text("[CrossOver]\n", encoding="utf-8")
            unix_dir = cx_root / "lib" / "wine" / "x86_64-unix"
            unix_dir.mkdir(parents=True)
            (unix_dir / "ntdll.so").write_text("cx-ntdll-so", encoding="utf-8")
            (unix_dir / "wine").write_text("cx-wine-stub", encoding="utf-8")
            (unix_dir / "winemac.so").write_text("cx-winemac-so", encoding="utf-8")
            for pe_arch in ("x86_64-windows", "i386-windows"):
                wdir = cx_root / "lib" / "wine" / pe_arch
                wdir.mkdir(parents=True)
                (wdir / "d3d9.dll").write_text(f"cx-wined3d-{pe_arch}", encoding="utf-8")
                (wdir / "kernel32.dll").write_text(f"cx-k32-{pe_arch}", encoding="utf-8")
                ddir = cx_root / "lib" / "dxvk" / pe_arch
                ddir.mkdir(parents=True)
                (ddir / "d3d9.dll").write_text(f"cx-dxvk-d3d9-{pe_arch}", encoding="utf-8")
                (ddir / "d3d11.dll").write_text(f"cx-dxvk-d3d11-{pe_arch}", encoding="utf-8")

            # Mock CrossOver bottle with pre-existing libc++.dll in syswow64 and env vars.
            bottle = root / "MyBottle"
            sys32 = bottle / "drive_c" / "windows" / "system32"
            sysw = bottle / "drive_c" / "windows" / "syswow64"
            sys32.mkdir(parents=True)
            sysw.mkdir(parents=True)
            (sysw / "libc++.dll").write_text("orig-bottle-libcxx", encoding="utf-8")
            conf = bottle / "cxbottle.conf"
            conf.write_text(
                '[Bottle]\n"WineArch" = "win64"\n\n'
                '[EnvironmentVariables]\n'
                '"WINEMSYNC" = "1"\n'
                '"CX_GRAPHICS_BACKEND" = "dxmt"\n',
                encoding="utf-8",
            )

            install_cmd = [
                str(bundle / "install.sh"),
                "--crossover",
                str(bottle),
                "--crossover-app",
                str(root / "CrossOver.app"),
                "--overlay-root",
                str(overlay_root),
            ]
            res1 = subprocess.run(install_cmd, capture_output=True, text=True, check=False)
            self.assertEqual(res1.returncode, 0, msg=res1.stderr)

            # Find created overlay dir.
            overlays = [p for p in overlay_root.iterdir() if p.is_dir()]
            self.assertEqual(len(overlays), 1)
            ov = overlays[0]
            self.assertTrue((ov / ".dxmt9-overlay").is_file())

            # Anchored loader/ntdll/wine must be real files (not symlinks).
            for rel in ("bin/wineloader", "lib/wine/x86_64-unix/ntdll.so", "lib/wine/x86_64-unix/wine"):
                p = ov / rel
                self.assertTrue(p.is_file(), msg=rel)
                self.assertFalse(p.is_symlink(), msg=f"{rel} must not be symlink")

            # Other CrossOver files remain symlinked and untouched.
            self.assertTrue((ov / "bin" / "wineserver").is_symlink())
            self.assertTrue((ov / "lib" / "wine" / "x86_64-unix" / "winemac.so").is_symlink())
            self.assertFalse((unix_dir / "winemetal_dxmt9.so").exists())
            self.assertEqual((cx_root / "lib" / "wine" / "i386-windows" / "d3d9.dll").read_text(), "cx-wined3d-i386-windows")

            # Builtin dxmt9 DLLs/SO overlaid in both lib/wine and lib/dxvk.
            self.assertEqual((ov / "lib" / "wine" / "x86_64-unix" / "winemetal_dxmt9.so").read_text(), "dxmt9-unix-x86_64")
            for pe_arch in ("x86_64-windows", "i386-windows"):
                self.assertEqual((ov / "lib" / "wine" / pe_arch / "d3d9.dll").read_text(), f"dxmt9-builtin-d3d9-{pe_arch}")
                self.assertEqual((ov / "lib" / "wine" / pe_arch / "winemetal_dxmt9.dll").read_text(), f"dxmt9-builtin-wm-{pe_arch}")
                self.assertEqual((ov / "lib" / "dxvk" / pe_arch / "d3d9.dll").read_text(), f"dxmt9-builtin-d3d9-{pe_arch}")
                self.assertTrue((ov / "lib" / "wine" / pe_arch / "kernel32.dll").is_symlink())

            # Runtime DLLs and winemetal_dxmt9.dll staged in system32/syswow64 with backup preserved.
            self.assertEqual((sys32 / "libc++.dll").read_text(), "dxmt9-libcxx-x64")
            self.assertEqual((sys32 / "libunwind.dll").read_text(), "dxmt9-unwind-x64")
            self.assertEqual((sys32 / "winemetal_dxmt9.dll").read_text(), "dxmt9-builtin-wm-x86_64-windows")
            self.assertEqual((sysw / "libc++.dll").read_text(), "dxmt9-libcxx-x86")
            self.assertEqual((sysw / "libc++.dll.dxmt9-bak").read_text(), "orig-bottle-libcxx")
            self.assertEqual((sysw / "libunwind.dll").read_text(), "dxmt9-unwind-x86")
            self.assertEqual((sysw / "winemetal_dxmt9.dll").read_text(), "dxmt9-builtin-wm-i386-windows")

            # cxbottle.conf updated while preserving existing env vars.
            conf_text = conf.read_text(encoding="utf-8")
            self.assertIn(f'"CX_ROOT" = "{ov.resolve()}"', conf_text)
            self.assertIn('"WINEMSYNC" = "1"', conf_text)
            self.assertIn('"CX_GRAPHICS_BACKEND" = "dxmt"', conf_text)

            # Reinstall must be idempotent and keep original backup intact.
            res2 = subprocess.run(install_cmd, capture_output=True, text=True, check=False)
            self.assertEqual(res2.returncode, 0, msg=res2.stderr)
            self.assertEqual((sysw / "libc++.dll.dxmt9-bak").read_text(), "orig-bottle-libcxx")
            self.assertEqual((sys32 / "winemetal_dxmt9.dll").read_text(), "dxmt9-builtin-wm-x86_64-windows")
            self.assertEqual((sysw / "winemetal_dxmt9.dll").read_text(), "dxmt9-builtin-wm-i386-windows")

            # Uninstall must remove overlay, remove CX_ROOT, keep other env vars, restore backup.
            res3 = subprocess.run(install_cmd + ["--uninstall"], capture_output=True, text=True, check=False)
            self.assertEqual(res3.returncode, 0, msg=res3.stderr)
            self.assertFalse(ov.exists())
            conf_after = conf.read_text(encoding="utf-8")
            self.assertNotIn('"CX_ROOT"', conf_after)
            self.assertIn('"WINEMSYNC" = "1"', conf_after)
            self.assertIn('"CX_GRAPHICS_BACKEND" = "dxmt"', conf_after)
            self.assertEqual((sysw / "libc++.dll").read_text(), "orig-bottle-libcxx")
            self.assertFalse((sysw / "libc++.dll.dxmt9-bak").exists())
            self.assertFalse((sys32 / "libc++.dll").exists())
            self.assertFalse((sysw / "libunwind.dll").exists())
            self.assertFalse((sys32 / "winemetal_dxmt9.dll").exists())
            self.assertFalse((sysw / "winemetal_dxmt9.dll").exists())

    def test_crossover_preview_arm64_and_win64_dual_host_overlays(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle = build_bundle(root, include_arm64=True, include_crossover_builtin=True)
            overlay_root = root / "preview_overlays"

            # Mock dual-host CrossOver Preview.app layout.
            cx_root = root / "CrossOver Preview.app" / "Contents" / "SharedSupport" / "CrossOver"
            (cx_root / "bin").mkdir(parents=True)
            (cx_root / "bin" / "wine").write_text("cx-preview-wine-perl", encoding="utf-8")
            (cx_root / "lib" / "x86_64").mkdir(parents=True)
            (cx_root / "lib" / "aarch64").mkdir(parents=True)

            a64_unix = cx_root / "lib" / "wine" / "aarch64-unix"
            (a64_unix / "wine.app" / "Contents" / "MacOS").mkdir(parents=True)
            (a64_unix / "wine.app" / "Contents" / "MacOS" / "wine").write_text("cx-arm64-wine-bin", encoding="utf-8")
            (a64_unix / "ntdll.so").write_text("cx-arm64-ntdll", encoding="utf-8")
            (a64_unix / "winemac.so").write_text("cx-arm64-winemac", encoding="utf-8")
            (a64_unix / "winemetal_dxmt9.so").write_text("preexisting-cx-so-arm64", encoding="utf-8")

            x64_unix = cx_root / "lib" / "wine" / "x86_64-unix"
            x64_unix.mkdir(parents=True)
            (x64_unix / "ntdll.so").write_text("cx-x64-ntdll", encoding="utf-8")
            (x64_unix / "wine").write_text("cx-x64-wine", encoding="utf-8")
            (x64_unix / "winemetal_dxmt9.so").write_text("preexisting-cx-so-x64", encoding="utf-8")

            for pe_arch in ("aarch64-windows", "x86_64-windows", "i386-windows"):
                wdir = cx_root / "lib" / "wine" / pe_arch
                wdir.mkdir(parents=True)
                (wdir / "d3d9.dll").write_text(f"cx-wined3d-{pe_arch}", encoding="utf-8")
                (wdir / "winemetal_dxmt9.dll").write_text(f"preexisting-cx-wm-{pe_arch}", encoding="utf-8")
                (wdir / "kernel32.dll").write_text(f"cx-k32-{pe_arch}", encoding="utf-8")
            (cx_root / "lib" / "wine" / "extra-dir").mkdir(parents=True)
            (cx_root / "lib" / "wine" / "extra-dir" / "marker.txt").write_text("keep", encoding="utf-8")
            for pe_arch in ("x86_64-windows", "i386-windows"):
                ddir = cx_root / "lib" / "dxvk" / pe_arch
                ddir.mkdir(parents=True)
                (ddir / "d3d9.dll").write_text(f"cx-dxvk-d3d9-{pe_arch}", encoding="utf-8")
            (cx_root / "lib" / "dxvk" / "extra.txt").write_text("dxvk-extra", encoding="utf-8")

            # 1) ARM64 bottle ("WineArch" = "arm64").
            arm64_bottle = root / "Arm64Bottle"
            a_sys32 = arm64_bottle / "drive_c" / "windows" / "system32"
            a_sysw = arm64_bottle / "drive_c" / "windows" / "syswow64"
            a_sys32.mkdir(parents=True)
            a_sysw.mkdir(parents=True)
            (arm64_bottle / "cxbottle.conf").write_text('[Bottle]\n"WineArch" = "arm64"\n', encoding="utf-8")

            rel_overlay_root = os.path.relpath(overlay_root, root)
            arm64_cmd = [
                str(bundle / "install.sh"),
                "--crossover",
                str(arm64_bottle),
                "--crossover-app",
                str(root / "CrossOver Preview.app"),
                "--overlay-root",
                rel_overlay_root,
            ]
            res = subprocess.run(arm64_cmd, cwd=root, capture_output=True, text=True, check=False)
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            self.assertIn("aarch64-unix", res.stdout)

            ov = next(p for p in overlay_root.iterdir() if p.is_dir())
            # Relative --overlay-root must be canonicalized to an absolute path in cxbottle.conf.
            self.assertIn(f'"CX_ROOT" = "{ov.resolve()}"', (arm64_bottle / "cxbottle.conf").read_text(encoding="utf-8"))
            # wine.app and ntdll.so must be real copies (not symlinks).
            self.assertTrue((ov / "lib/wine/aarch64-unix/wine.app").is_dir())
            self.assertFalse((ov / "lib/wine/aarch64-unix/wine.app").is_symlink())
            self.assertFalse((ov / "lib/wine/aarch64-unix/ntdll.so").is_symlink())
            # All lib/wine and lib/dxvk entries preserved; aarch64-windows overlaid.
            self.assertTrue((ov / "lib/wine/extra-dir").is_symlink())
            self.assertTrue((ov / "lib/dxvk/extra.txt").is_symlink())
            for pe_arch in ("aarch64-windows", "x86_64-windows", "i386-windows"):
                self.assertEqual(
                    (ov / "lib/wine" / pe_arch / "d3d9.dll").read_text(encoding="utf-8"),
                    f"dxmt9-builtin-d3d9-{pe_arch}",
                )
                self.assertEqual(
                    (ov / "lib/wine" / pe_arch / "winemetal_dxmt9.dll").read_text(encoding="utf-8"),
                    f"dxmt9-builtin-wm-{pe_arch}",
                )
                # No symlink write-through into CrossOver Preview.app.
                self.assertEqual(
                    (cx_root / "lib/wine" / pe_arch / "winemetal_dxmt9.dll").read_text(encoding="utf-8"),
                    f"preexisting-cx-wm-{pe_arch}",
                )
            self.assertEqual((a64_unix / "winemetal_dxmt9.so").read_text(encoding="utf-8"), "preexisting-cx-so-arm64")
            self.assertEqual((x64_unix / "winemetal_dxmt9.so").read_text(encoding="utf-8"), "preexisting-cx-so-x64")
            # ARM64X static builtin needs no libc++.dll/libunwind.dll in system32.
            self.assertEqual((a_sys32 / "winemetal_dxmt9.dll").read_text(encoding="utf-8"), "dxmt9-builtin-wm-aarch64-windows")
            self.assertFalse((a_sys32 / "libc++.dll").exists())
            self.assertFalse((a_sys32 / "libunwind.dll").exists())
            self.assertEqual((a_sysw / "winemetal_dxmt9.dll").read_text(encoding="utf-8"), "dxmt9-builtin-wm-i386-windows")
            self.assertEqual((a_sysw / "libc++.dll").read_text(encoding="utf-8"), "dxmt9-libcxx-x86")

            # Uninstall with relative --overlay-root also resolves identically.
            un_res = subprocess.run(arm64_cmd + ["--uninstall"], cwd=root, capture_output=True, text=True, check=False)
            self.assertEqual(un_res.returncode, 0, msg=un_res.stderr)
            self.assertFalse(ov.exists())
            self.assertFalse((a_sys32 / "winemetal_dxmt9.dll").exists())

            # 2) win64 bottle on dual-host CrossOver Preview selects x86_64-unix.
            win64_bottle = root / "Win64Bottle"
            w_sys32 = win64_bottle / "drive_c" / "windows" / "system32"
            w_sysw = win64_bottle / "drive_c" / "windows" / "syswow64"
            w_sys32.mkdir(parents=True)
            w_sysw.mkdir(parents=True)
            (win64_bottle / "cxbottle.conf").write_text('[Bottle]\n"WineArch" = "win64"\n', encoding="utf-8")
            win64_res = subprocess.run(
                [
                    str(bundle / "install.sh"),
                    "--crossover",
                    str(win64_bottle),
                    "--crossover-app",
                    str(root / "CrossOver Preview.app"),
                    "--overlay-root",
                    str(overlay_root),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(win64_res.returncode, 0, msg=win64_res.stderr)
            self.assertIn("x86_64-unix", win64_res.stdout)
            self.assertEqual((w_sys32 / "winemetal_dxmt9.dll").read_text(encoding="utf-8"), "dxmt9-builtin-wm-x86_64-windows")
            self.assertEqual((w_sys32 / "libc++.dll").read_text(encoding="utf-8"), "dxmt9-libcxx-x64")
            self.assertEqual((w_sysw / "winemetal_dxmt9.dll").read_text(encoding="utf-8"), "dxmt9-builtin-wm-i386-windows")

    def test_crossover_preview_arm64_fex_x87_lifecycle(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle = build_bundle(root, include_arm64=True, include_crossover_builtin=True)
            overlay_root = root / "preview_fex_overlays"

            cx_root = root / "CrossOver Preview.app" / "Contents" / "SharedSupport" / "CrossOver"
            (cx_root / "bin").mkdir(parents=True)
            (cx_root / "bin" / "wine").write_text("cx-preview-wine", encoding="utf-8")
            a64_unix = cx_root / "lib" / "wine" / "aarch64-unix"
            (a64_unix / "wine.app" / "Contents" / "MacOS").mkdir(parents=True)
            (a64_unix / "wine.app" / "Contents" / "MacOS" / "wine").write_text("cx-arm64-wine", encoding="utf-8")
            (a64_unix / "ntdll.so").write_text("cx-arm64-ntdll", encoding="utf-8")
            (a64_unix / "libwow64fex.so").write_bytes(b"fex-unix")
            for pe_arch in ("aarch64-windows", "i386-windows"):
                wdir = cx_root / "lib" / "wine" / pe_arch
                wdir.mkdir(parents=True)
                (wdir / "d3d9.dll").write_text(f"cx-{pe_arch}", encoding="utf-8")

            # 1) Fresh ARM64 bottle auto-sets FEX_X87REDUCEDPRECISION=1, idempotent on reinstall, removed on uninstall.
            bottle = root / "FexBottle"
            (bottle / "drive_c" / "windows" / "system32").mkdir(parents=True)
            (bottle / "drive_c" / "windows" / "syswow64").mkdir(parents=True)
            conf = bottle / "cxbottle.conf"
            conf.write_text('[Bottle]\n"WineArch" = "arm64"\n', encoding="utf-8")

            cmd = [
                str(bundle / "install.sh"),
                "--crossover",
                str(bottle),
                "--crossover-app",
                str(root / "CrossOver Preview.app"),
                "--overlay-root",
                str(overlay_root),
            ]
            r1 = subprocess.run(cmd, capture_output=True, text=True, check=False)
            self.assertEqual(r1.returncode, 0, msg=r1.stderr)
            self.assertIn('"FEX_X87REDUCEDPRECISION" = "1"', conf.read_text(encoding="utf-8"))

            r2 = subprocess.run(cmd, capture_output=True, text=True, check=False)
            self.assertEqual(r2.returncode, 0, msg=r2.stderr)
            self.assertEqual(conf.read_text(encoding="utf-8").count('"FEX_X87REDUCEDPRECISION"'), 1)

            r_un = subprocess.run(cmd + ["--uninstall"], capture_output=True, text=True, check=False)
            self.assertEqual(r_un.returncode, 0, msg=r_un.stderr)
            self.assertNotIn("FEX_X87REDUCEDPRECISION", conf.read_text(encoding="utf-8"))

            # 2) Pre-existing value "0" is preserved in auto mode, overridden by --fex-x87 on, restored on uninstall.
            conf.write_text(
                '[Bottle]\n"WineArch" = "arm64"\n\n[EnvironmentVariables]\n"FEX_X87REDUCEDPRECISION" = "0"\n',
                encoding="utf-8",
            )
            r_auto = subprocess.run(cmd, capture_output=True, text=True, check=False)
            self.assertEqual(r_auto.returncode, 0, msg=r_auto.stderr)
            self.assertIn('"FEX_X87REDUCEDPRECISION" = "0"', conf.read_text(encoding="utf-8"))

            r_on = subprocess.run(cmd + ["--fex-x87", "on"], capture_output=True, text=True, check=False)
            self.assertEqual(r_on.returncode, 0, msg=r_on.stderr)
            self.assertIn('"FEX_X87REDUCEDPRECISION" = "1"', conf.read_text(encoding="utf-8"))

            r_un2 = subprocess.run(cmd + ["--uninstall"], capture_output=True, text=True, check=False)
            self.assertEqual(r_un2.returncode, 0, msg=r_un2.stderr)
            self.assertIn('"FEX_X87REDUCEDPRECISION" = "0"', conf.read_text(encoding="utf-8"))

            # 3) --fex-x87 off skips setting on fresh bottle.
            conf.write_text('[Bottle]\n"WineArch" = "arm64"\n', encoding="utf-8")
            r_off = subprocess.run(cmd + ["--fex-x87", "off"], capture_output=True, text=True, check=False)
            self.assertEqual(r_off.returncode, 0, msg=r_off.stderr)
            self.assertNotIn("FEX_X87REDUCEDPRECISION", conf.read_text(encoding="utf-8"))

    def test_crossover_symlinked_bin_hosted_application(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle = build_bundle(root, include_crossover_builtin=True)
            overlay_root = root / "ov_sym"

            cx_root = root / "CrossOver.app" / "Contents" / "SharedSupport" / "CrossOver"
            hosted = cx_root / "CrossOver-Hosted Application"
            hosted.mkdir(parents=True)
            (hosted / "wineloader").write_text("cx-hosted-wineloader", encoding="utf-8")
            (hosted / "wineserver").write_text("cx-hosted-wineserver", encoding="utf-8")
            os.symlink("CrossOver-Hosted Application", cx_root / "bin")
            unix_dir = cx_root / "lib" / "wine" / "x86_64-unix"
            unix_dir.mkdir(parents=True)
            (unix_dir / "ntdll.so").write_text("cx-ntdll", encoding="utf-8")
            (unix_dir / "wine").write_text("cx-wine", encoding="utf-8")
            for pe_arch in ("x86_64-windows", "i386-windows"):
                wdir = cx_root / "lib" / "wine" / pe_arch
                wdir.mkdir(parents=True)
                (wdir / "d3d9.dll").write_text(f"cx-d3d9-{pe_arch}", encoding="utf-8")
                (wdir / "winemetal_dxmt9.dll").write_text(f"orig-cx-wm-{pe_arch}", encoding="utf-8")

            bottle = root / "Bottle26"
            (bottle / "drive_c" / "windows" / "system32").mkdir(parents=True)
            (bottle / "drive_c" / "windows" / "syswow64").mkdir(parents=True)
            (bottle / "cxbottle.conf").write_text('[Bottle]\n"WineArch" = "win64"\n', encoding="utf-8")

            res = subprocess.run(
                [
                    str(bundle / "install.sh"),
                    "--crossover",
                    str(bottle),
                    "--crossover-app",
                    str(root / "CrossOver.app"),
                    "--overlay-root",
                    str(overlay_root),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            ov = next(p for p in overlay_root.iterdir() if p.is_dir())
            self.assertTrue((ov / "bin").is_symlink())
            self.assertEqual(os.readlink(ov / "bin"), "CrossOver-Hosted Application")
            self.assertTrue((ov / "CrossOver-Hosted Application").is_dir())
            self.assertFalse((ov / "CrossOver-Hosted Application").is_symlink())
            self.assertFalse((ov / "CrossOver-Hosted Application" / "wineloader").is_symlink())
            self.assertTrue((ov / "CrossOver-Hosted Application" / "wineserver").is_symlink())
            # Ensure pre-existing winemetal_dxmt9.dll in CrossOver.app was not overwritten.
            self.assertEqual(
                (cx_root / "lib/wine/x86_64-windows/winemetal_dxmt9.dll").read_text(encoding="utf-8"),
                "orig-cx-wm-x86_64-windows",
            )

    def test_d3d8_app_local_modes_backup_and_foreign_preservation(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle = build_bundle(root, include_d3d8=True)
            game = root / "GameD3D8"
            game.mkdir()
            make_synthetic_pe(game / "Game.exe", is_64bit=False)
            (game / "d3d8.dll").write_text("third-party-d3d8to9", encoding="utf-8")

            # Auto mode refuses to overwrite existing d3d8.dll without --backup.
            fail_res = subprocess.run(
                [str(bundle / "install.sh"), str(game)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(fail_res.returncode, 0)
            self.assertEqual((game / "d3d8.dll").read_text(encoding="utf-8"), "third-party-d3d8to9")

            # --d3d8 off skips installing d3d8.dll and preserves foreign d3d8.dll on uninstall.
            off_res = subprocess.run(
                [str(bundle / "install.sh"), str(game), "--d3d8", "off"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(off_res.returncode, 0, msg=off_res.stderr)
            self.assertEqual((game / "d3d9.dll").read_text(encoding="utf-8"), "dxmt9-d3d9-x86")
            self.assertEqual((game / "d3d8.dll").read_text(encoding="utf-8"), "third-party-d3d8to9")
            self.assertFalse((game / "d3d8.dll.dxmt9-bak").exists())

            un_off = subprocess.run(
                [str(bundle / "install.sh"), str(game), "--uninstall"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(un_off.returncode, 0, msg=un_off.stderr)
            self.assertEqual((game / "d3d8.dll").read_text(encoding="utf-8"), "third-party-d3d8to9")
            self.assertIn("preserving non-dxmt9", un_off.stderr)

            # With --backup, auto mode installs dxmt9 d3d8.dll and restores backup on uninstall.
            on_res = subprocess.run(
                [str(bundle / "install.sh"), str(game), "--backup"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(on_res.returncode, 0, msg=on_res.stderr)
            self.assertEqual((game / "d3d8.dll").read_text(encoding="utf-8"), "dxmt9-d3d8-x86")
            self.assertEqual((game / "d3d8.dll.dxmt9-bak").read_text(encoding="utf-8"), "third-party-d3d8to9")

            un_on = subprocess.run(
                [str(bundle / "install.sh"), str(game), "--uninstall"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(un_on.returncode, 0, msg=un_on.stderr)
            self.assertEqual((game / "d3d8.dll").read_text(encoding="utf-8"), "third-party-d3d8to9")
            self.assertFalse((game / "d3d8.dll.dxmt9-bak").exists())

            # Fresh install removes dxmt9-owned d3d8.dll cleanly on uninstall even without backup.
            (game / "d3d8.dll").unlink()
            fresh_res = subprocess.run(
                [str(bundle / "install.sh"), str(game), "--d3d8", "on"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(fresh_res.returncode, 0, msg=fresh_res.stderr)
            self.assertEqual((game / "d3d8.dll").read_text(encoding="utf-8"), "dxmt9-d3d8-x86")
            un_fresh = subprocess.run(
                [str(bundle / "install.sh"), str(game), "--uninstall"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(un_fresh.returncode, 0, msg=un_fresh.stderr)
            self.assertFalse((game / "d3d8.dll").exists())

            # --d3d8 on rejects non-x86 game directories and missing bundle d3d8.dll.
            game64 = root / "Game64"
            game64.mkdir()
            make_synthetic_pe(game64 / "Game64.exe", is_64bit=True)
            bad64 = subprocess.run(
                [str(bundle / "install.sh"), str(game64), "--d3d8", "on"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(bad64.returncode, 0)
            self.assertIn("only supported for 32-bit x86", bad64.stderr)

            bundle_no_d8 = root / "bundle_no_d8"
            shutil.copytree(bundle, bundle_no_d8)
            (bundle_no_d8 / "pe/x86/d3d8.dll").unlink()
            bad_missing = subprocess.run(
                [str(bundle_no_d8 / "install.sh"), str(game), "--d3d8", "on"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(bad_missing.returncode, 0)
            self.assertIn("missing", bad_missing.stderr)

    def test_crossover_overlay_d3d8_auto_and_off(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle = build_bundle(root, include_crossover_builtin=True, include_d3d8=True)
            overlay_root = root / "ov_d8"

            cx_root = root / "CrossOver.app" / "Contents" / "SharedSupport" / "CrossOver"
            (cx_root / "bin").mkdir(parents=True)
            (cx_root / "bin" / "wineloader").write_text("cx-wineloader", encoding="utf-8")
            unix_dir = cx_root / "lib" / "wine" / "x86_64-unix"
            unix_dir.mkdir(parents=True)
            (unix_dir / "ntdll.so").write_text("cx-ntdll", encoding="utf-8")
            (unix_dir / "wine").write_text("cx-wine", encoding="utf-8")
            for pe_arch in ("x86_64-windows", "i386-windows"):
                wdir = cx_root / "lib" / "wine" / pe_arch
                wdir.mkdir(parents=True)
                (wdir / "d3d9.dll").write_text(f"cx-d3d9-{pe_arch}", encoding="utf-8")
                if pe_arch == "i386-windows":
                    (wdir / "d3d8.dll").write_text("cx-orig-d3d8", encoding="utf-8")
                    ddir = cx_root / "lib" / "dxvk" / pe_arch
                    ddir.mkdir(parents=True)
                    (ddir / "d3d9.dll").write_text("cx-dxvk-d3d9", encoding="utf-8")
                    (ddir / "d3d8.dll").write_text("cx-dxvk-d3d8", encoding="utf-8")

            bottle = root / "BottleD8"
            (bottle / "drive_c" / "windows" / "system32").mkdir(parents=True)
            (bottle / "drive_c" / "windows" / "syswow64").mkdir(parents=True)
            (bottle / "cxbottle.conf").write_text('[Bottle]\n"WineArch" = "win64"\n', encoding="utf-8")

            cmd = [
                str(bundle / "install.sh"),
                "--crossover",
                str(bottle),
                "--crossover-app",
                str(root / "CrossOver.app"),
                "--overlay-root",
                str(overlay_root),
            ]
            r_auto = subprocess.run(cmd, capture_output=True, text=True, check=False)
            self.assertEqual(r_auto.returncode, 0, msg=r_auto.stderr)
            ov = next(p for p in overlay_root.iterdir() if p.is_dir())
            ov_d8 = ov / "lib/wine/i386-windows/d3d8.dll"
            self.assertTrue(ov_d8.is_file() and not ov_d8.is_symlink())
            self.assertEqual(ov_d8.read_text(encoding="utf-8"), "dxmt9-builtin-d3d8-i386-windows")
            self.assertEqual((ov / "lib/dxvk/i386-windows/d3d8.dll").resolve(), ov_d8.resolve())
            self.assertEqual((cx_root / "lib/wine/i386-windows/d3d8.dll").read_text(encoding="utf-8"), "cx-orig-d3d8")

            r_off = subprocess.run(cmd + ["--d3d8", "off"], capture_output=True, text=True, check=False)
            self.assertEqual(r_off.returncode, 0, msg=r_off.stderr)
            self.assertTrue((ov / "lib/wine/i386-windows/d3d8.dll").is_symlink())
            self.assertEqual((ov / "lib/wine/i386-windows/d3d8.dll").read_text(encoding="utf-8"), "cx-orig-d3d8")
            self.assertEqual((ov / "lib/dxvk/i386-windows/d3d8.dll").read_text(encoding="utf-8"), "cx-dxvk-d3d8")

    def test_standalone_wine_prefix_x86_64_install_reinstall_and_uninstall_with_wine_bin(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle = build_bundle(root, include_d3d8=True)
            prefix = self._make_prefix(root / "prefix64", None)
            sys32 = prefix / "drive_c" / "windows" / "system32"
            wow64 = prefix / "drive_c" / "windows" / "syswow64"
            sys32.mkdir(parents=True)
            wow64.mkdir(parents=True)
            make_synthetic_pe(sys32 / "ntdll.dll", is_64bit=True, machine=0x8664)
            (sys32 / "d3d9.dll").write_text("orig-sys32-d3d9", encoding="utf-8")
            (sys32 / "winemetal.dll").write_text("upstream-dxmt-dll", encoding="utf-8")
            (sys32 / "winemetal.so").write_text("upstream-dxmt-so", encoding="utf-8")
            (wow64 / "d3d9.dll").write_text("orig-wow64-d3d9", encoding="utf-8")
            (wow64 / "d3d8.dll").write_text("orig-wow64-d3d8", encoding="utf-8")
            (prefix / "user.reg").write_text("WINE REGISTRY Version 2\n", encoding="utf-8")

            log_path = root / "wine.log"
            wine_bin = self._make_stub_wine(root, log_path, query_exists=False)
            res = subprocess.run(
                [
                    str(bundle / "install.sh"),
                    "--wine-prefix",
                    str(prefix),
                    "--wine-bin",
                    str(wine_bin),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            self.assertEqual((sys32 / "d3d9.dll").read_text(encoding="utf-8"), "dxmt9-d3d9-x64")
            self.assertEqual((sys32 / "d3d9.dll.dxmt9-bak").read_text(encoding="utf-8"), "orig-sys32-d3d9")
            self.assertEqual((sys32 / "winemetal_dxmt9.dll").read_text(encoding="utf-8"), "dxmt9-wm-x64")
            self.assertEqual((sys32 / "winemetal_dxmt9.so").read_text(encoding="utf-8"), "dxmt9-unix-x86_64")
            self.assertEqual((wow64 / "d3d9.dll").read_text(encoding="utf-8"), "dxmt9-d3d9-x86")
            self.assertEqual((wow64 / "d3d9.dll.dxmt9-bak").read_text(encoding="utf-8"), "orig-wow64-d3d9")
            self.assertEqual((wow64 / "d3d8.dll").read_text(encoding="utf-8"), "dxmt9-d3d8-x86")
            self.assertEqual((wow64 / "d3d8.dll.dxmt9-bak").read_text(encoding="utf-8"), "orig-wow64-d3d8")
            self.assertEqual((wow64 / "winemetal_dxmt9.dll").read_text(encoding="utf-8"), "dxmt9-wm-x86")
            self.assertEqual((wow64 / "winemetal_dxmt9.so").read_text(encoding="utf-8"), "dxmt9-unix-x86_64")
            self.assertTrue((prefix / ".dxmt9-prefix").is_file())
            self.assertEqual((sys32 / "winemetal.dll").read_text(encoding="utf-8"), "upstream-dxmt-dll")
            self.assertEqual((sys32 / "winemetal.so").read_text(encoding="utf-8"), "upstream-dxmt-so")

            calls = log_path.read_text(encoding="utf-8").splitlines()
            self.assertTrue(any("DllOverrides" in c and "/v d3d9" in c and "native,builtin" in c for c in calls), msg=calls)
            self.assertTrue(any("DllOverrides" in c and "/v d3d8" in c and "native,builtin" in c for c in calls), msg=calls)
            self.assertTrue(any("RetinaMode" in c and "/d N" in c for c in calls), msg=calls)

            # Reinstall with --d3d8 off keeps original d3d9 backups, restores d3d8.dll, deletes d3d8 override.
            log2 = root / "wine2.log"
            wine_bin2 = self._make_stub_wine(root, log2, query_exists=False)
            re_res = subprocess.run(
                [
                    str(bundle / "install.sh"),
                    "--wine-prefix",
                    str(prefix),
                    "--d3d8",
                    "off",
                    "--wine-bin",
                    str(wine_bin2),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(re_res.returncode, 0, msg=re_res.stderr)
            self.assertEqual((sys32 / "d3d9.dll.dxmt9-bak").read_text(encoding="utf-8"), "orig-sys32-d3d9")
            self.assertEqual((wow64 / "d3d8.dll").read_text(encoding="utf-8"), "orig-wow64-d3d8")
            self.assertFalse((wow64 / "d3d8.dll.dxmt9-bak").exists())
            calls2 = log2.read_text(encoding="utf-8").splitlines()
            self.assertTrue(any("reg delete" in c and "DllOverrides" in c and "/v d3d8" in c for c in calls2), msg=calls2)

            # Uninstall restores originals, deletes managed files & marker, deletes d3d9 override.
            log3 = root / "wine3.log"
            wine_bin3 = self._make_stub_wine(root, log3, query_exists=False)
            un_res = subprocess.run(
                [
                    str(bundle / "install.sh"),
                    "--wine-prefix",
                    str(prefix),
                    "--uninstall",
                    "--wine-bin",
                    str(wine_bin3),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(un_res.returncode, 0, msg=un_res.stderr)
            self.assertEqual((sys32 / "d3d9.dll").read_text(encoding="utf-8"), "orig-sys32-d3d9")
            self.assertEqual((wow64 / "d3d9.dll").read_text(encoding="utf-8"), "orig-wow64-d3d9")
            self.assertEqual((wow64 / "d3d8.dll").read_text(encoding="utf-8"), "orig-wow64-d3d8")
            for p in (sys32, wow64):
                self.assertFalse((p / "winemetal_dxmt9.dll").exists())
                self.assertFalse((p / "winemetal_dxmt9.so").exists())
                self.assertFalse((p / "libc++.dll").exists())
                self.assertFalse((p / "libunwind.dll").exists())
            self.assertFalse((prefix / ".dxmt9-prefix").exists())
            self.assertEqual((sys32 / "winemetal.dll").read_text(encoding="utf-8"), "upstream-dxmt-dll")
            self.assertEqual((sys32 / "winemetal.so").read_text(encoding="utf-8"), "upstream-dxmt-so")
            calls3 = log3.read_text(encoding="utf-8").splitlines()
            self.assertTrue(any("reg delete" in c and "DllOverrides" in c and "/v d3d9" in c for c in calls3), msg=calls3)

    def test_standalone_wine_prefix_arm64_fex_auto_detect_and_offline_registry(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle = build_bundle(root, include_arm64=True, include_d3d8=True)
            shutil.rmtree(bundle / "unix" / "x86_64-unix")
            shutil.rmtree(bundle / "pe" / "x64")

            prefix = root / "prefix_arm64"
            sys32 = prefix / "drive_c" / "windows" / "system32"
            wow64 = prefix / "drive_c" / "windows" / "syswow64"
            sys32.mkdir(parents=True)
            wow64.mkdir(parents=True)
            make_synthetic_pe(sys32 / "ntdll.dll", is_64bit=True, machine=0xAA64)
            (sys32 / "d3d9.dll").write_text("orig-arm64-d3d9", encoding="utf-8")
            (wow64 / "d3d9.dll").write_text("orig-arm64-wow64-d3d9", encoding="utf-8")
            (prefix / "system.reg").write_text(
                "WINE REGISTRY Version 2\n"
                "\n[Software\\\\Microsoft\\\\Wow64\\\\x86] 1700000000\n"
                '@="libwow64fex.dll"\n'
                "\n[System\\\\ControlSet001\\\\Control\\\\Session Manager\\\\Environment] 1700000000\n"
                '"OS"="Windows_NT"\n',
                encoding="utf-8",
            )
            (prefix / "user.reg").write_text(
                "WINE REGISTRY Version 2\n"
                "\n[Software\\\\Wine\\\\DllOverrides] 1700000000\n"
                "#time=1dd8d22640e01a8\n"
                '"d3d9"="builtin"\n',
                encoding="utf-8",
            )

            offline_env = {"PATH": "/usr/bin:/bin", "HOME": str(root)}
            res = subprocess.run(
                [str(bundle / "install.sh"), "--wine-prefix", str(prefix)],
                capture_output=True,
                text=True,
                env=offline_env,
                check=False,
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            self.assertEqual((sys32 / "d3d9.dll").read_text(encoding="utf-8"), "dxmt9-d3d9-arm64x")
            self.assertEqual((sys32 / "winemetal_dxmt9.so").read_text(encoding="utf-8"), "dxmt9-unix-aarch64")
            self.assertEqual((wow64 / "d3d9.dll").read_text(encoding="utf-8"), "dxmt9-d3d9-x86")
            self.assertEqual((wow64 / "d3d8.dll").read_text(encoding="utf-8"), "dxmt9-d3d8-x86")
            self.assertEqual((wow64 / "winemetal_dxmt9.so").read_text(encoding="utf-8"), "dxmt9-unix-aarch64")

            user_reg = (prefix / "user.reg").read_text(encoding="utf-8")
            self.assertIn('"d3d9"="native,builtin"', user_reg)
            self.assertIn('"d3d8"="native,builtin"', user_reg)
            self.assertIn('"RetinaMode"="N"', user_reg)
            sys_reg = (prefix / "system.reg").read_text(encoding="utf-8")
            self.assertIn('"FEX_X87REDUCEDPRECISION"="1"', sys_reg)
            self.assertEqual(sys_reg.count("Session Manager\\\\Environment]"), 1, msg=sys_reg)

            un_res = subprocess.run(
                [str(bundle / "install.sh"), "--wine-prefix", str(prefix), "--uninstall"],
                capture_output=True,
                text=True,
                env=offline_env,
                check=False,
            )
            self.assertEqual(un_res.returncode, 0, msg=un_res.stderr)
            self.assertEqual((sys32 / "d3d9.dll").read_text(encoding="utf-8"), "orig-arm64-d3d9")
            self.assertEqual((wow64 / "d3d9.dll").read_text(encoding="utf-8"), "orig-arm64-wow64-d3d9")
            self.assertFalse((wow64 / "d3d8.dll").exists())
            self.assertFalse((prefix / ".dxmt9-prefix").exists())

            user_reg_after = (prefix / "user.reg").read_text(encoding="utf-8")
            self.assertIn('"d3d9"="builtin"', user_reg_after)
            self.assertNotIn('"d3d8"', user_reg_after)
            self.assertNotIn('"RetinaMode"', user_reg_after)
            sys_reg_after = (prefix / "system.reg").read_text(encoding="utf-8")
            self.assertNotIn("FEX_X87REDUCEDPRECISION", sys_reg_after)

    def test_standalone_wine_prefix_win32_and_guardrails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundle = build_bundle(root, include_d3d8=True)
            prefix32 = root / "prefix32"
            sys32 = prefix32 / "drive_c" / "windows" / "system32"
            sys32.mkdir(parents=True)
            (prefix32 / "system.reg").write_text("WINE REGISTRY Version 2\n#arch=win32\n", encoding="utf-8")
            (prefix32 / "user.reg").write_text("WINE REGISTRY Version 2\n", encoding="utf-8")
            offline_env = {"PATH": "/usr/bin:/bin", "HOME": str(root)}

            # Guardrail: --wine-prefix cannot be combined with --crossover.
            both_res = subprocess.run(
                [str(bundle / "install.sh"), "--wine-prefix", str(prefix32), "--crossover", "TestBottle"],
                capture_output=True,
                text=True,
                env=offline_env,
                check=False,
            )
            self.assertEqual(both_res.returncode, 2)

            # Guardrail: --uninstall refuses without .dxmt9-prefix marker.
            no_marker = subprocess.run(
                [str(bundle / "install.sh"), "--wine-prefix", str(prefix32), "--uninstall"],
                capture_output=True,
                text=True,
                env=offline_env,
                check=False,
            )
            self.assertEqual(no_marker.returncode, 1)

            # Guardrail: missing drive_c/windows/system32 exits 1.
            empty_prefix = root / "empty_prefix"
            empty_prefix.mkdir()
            bad_dir = subprocess.run(
                [str(bundle / "install.sh"), "--wine-prefix", str(empty_prefix)],
                capture_output=True,
                text=True,
                env=offline_env,
                check=False,
            )
            self.assertEqual(bad_dir.returncode, 1)

            # Pure win32 prefix installs x86 + d3d8.dll into system32 only and uninstalls cleanly.
            ok_res = subprocess.run(
                [str(bundle / "install.sh"), "--wine-prefix", str(prefix32)],
                capture_output=True,
                text=True,
                env=offline_env,
                check=False,
            )
            self.assertEqual(ok_res.returncode, 0, msg=ok_res.stderr)
            self.assertEqual((sys32 / "d3d9.dll").read_text(encoding="utf-8"), "dxmt9-d3d9-x86")
            self.assertEqual((sys32 / "d3d8.dll").read_text(encoding="utf-8"), "dxmt9-d3d8-x86")
            self.assertEqual((sys32 / "winemetal_dxmt9.so").read_text(encoding="utf-8"), "dxmt9-unix-x86_64")
            self.assertFalse((prefix32 / "drive_c" / "windows" / "syswow64").exists())

            un_res = subprocess.run(
                [str(bundle / "install.sh"), "--wine-prefix", str(prefix32), "--uninstall"],
                capture_output=True,
                text=True,
                env=offline_env,
                check=False,
            )
            self.assertEqual(un_res.returncode, 0, msg=un_res.stderr)
            self.assertFalse((sys32 / "d3d9.dll").exists())
            self.assertFalse((sys32 / "d3d8.dll").exists())
            self.assertFalse((prefix32 / ".dxmt9-prefix").exists())


if __name__ == "__main__":
    unittest.main()
