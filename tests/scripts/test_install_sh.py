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


def make_synthetic_pe(path: Path, is_64bit: bool) -> None:
    buf = bytearray(0x120)
    buf[0:2] = b"MZ"
    pe_offset = 0x80
    struct.pack_into("<I", buf, 0x3C, pe_offset)
    buf[pe_offset : pe_offset + 4] = b"PE\x00\x00"
    magic = 0x020B if is_64bit else 0x010B
    struct.pack_into("<H", buf, pe_offset + 24, magic)
    path.write_bytes(bytes(buf))


def build_bundle(root: Path) -> Path:
    bundle = root / "bundle"
    for arch in ("x64", "x86"):
        pe_dir = bundle / "pe" / arch
        pe_dir.mkdir(parents=True, exist_ok=True)
        (pe_dir / "d3d9.dll").write_text(f"dxmt9-d3d9-{arch}", encoding="utf-8")
        (pe_dir / "winemetal_dxmt9.dll").write_text(f"dxmt9-wm-{arch}", encoding="utf-8")
        (pe_dir / "libc++.dll").write_text(f"dxmt9-libcxx-{arch}", encoding="utf-8")
        (pe_dir / "libunwind.dll").write_text(f"dxmt9-unwind-{arch}", encoding="utf-8")
    unix_dir = bundle / "unix" / "x86_64-unix"
    unix_dir.mkdir(parents=True, exist_ok=True)
    (unix_dir / "winemetal_dxmt9.so").write_text("dxmt9-unix-so", encoding="utf-8")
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
            self.assertEqual((game / "winemetal_dxmt9.so").read_text(encoding="utf-8"), "dxmt9-unix-so")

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


if __name__ == "__main__":
    unittest.main()
