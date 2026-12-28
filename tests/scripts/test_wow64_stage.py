from __future__ import annotations

import struct
import subprocess
import tempfile
import unittest
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
INSTALLER = REPO_ROOT / "scripts" / "install" / "install_heroic_wine.sh"


def make_x86_pe(path: Path) -> None:
    data = bytearray(0x120)
    data[0:2] = b"MZ"
    struct.pack_into("<I", data, 0x3C, 0x80)
    data[0x80:0x84] = b"PE\0\0"
    struct.pack_into("<H", data, 0x84, 0x014C)
    struct.pack_into("<H", data, 0x98, 0x010B)
    path.write_bytes(data)


def make_arm64_macho(path: Path) -> None:
    data = bytearray(64)
    struct.pack_into("<IiiIIIII", data, 0, 0xFEEDFACF, 0x0100000C, 0, 6, 0, 0, 0, 0)
    path.write_bytes(data)


class DxcaStageTests(unittest.TestCase):
    def test_launcher_stages_matching_unix_and_pe_builds(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "audio checkout"
            stage = root / "scripts/wine/stage_dxca.py"
            stage.parent.mkdir(parents=True)
            stage.touch()
            wrapper = root / "scripts/run_python.sh"
            wrapper.write_text('#!/bin/bash\nprintf "%s\\n" "$@" >&2\n')
            wrapper.chmod(0o755)
            wow64 = root / "build-win32-x86-builtin"
            wow64.mkdir()
            for host, arch, pe, option in (
                ("arm64", "aarch64", "arm64x", "--pe-arm64x-build-dir"),
                ("x86_64", "x86_64", "x64-builtin", "--pe-x64-build-dir"),
            ):
                with self.subTest(host=host):
                    unix = root / f"build-{host}-builtin"
                    native = root / f"build-win32-{pe}"
                    unix.mkdir()
                    native.mkdir()
                    wine = root / host
                    (wine / f"lib/wine/{arch}-unix").mkdir(parents=True)
                    prefix = root / "prefix"
                    env = {
                        "PATH": "/usr/bin:/bin",
                        "DXCA_ROOT": str(root),
                        "DXMT9_EXPERIMENT_WINE_HOST_ARCH": host,
                        "DXMT9_EXPERIMENT_WINE_ROOT": str(wine),
                        "DXMT9_EXPERIMENT_PREFIX": str(prefix),
                    }
                    command = [
                        "bash", "-c",
                        'source experiments/launchers/common.sh; codesign() { :; }; '
                        'exp_stage_dxca --include-xaudio2 --include-xact xactengine2_9.dll',
                    ]
                    result = subprocess.run(command, cwd=REPO_ROOT, env=env,
                                            capture_output=True, text=True, check=True)
                    self.assertEqual(result.stderr.splitlines()[:-1], [
                        str(stage), "--wine-root", str(wine), "--prefix", str(prefix),
                        "--unix-arch", arch, "--unix-build-dir", str(unix),
                        "--wow64-pe-build-dir", str(wow64), option, str(native),
                        "--include-xaudio2", "--include-xact", "xactengine2_9.dll",
                    ])
                    env["DXMT9_EXPERIMENT_SKIP_DXCA_STAGE"] = "1"
                    skipped = subprocess.run(command, cwd=REPO_ROOT, env=env,
                                             capture_output=True, text=True, check=True)
                    self.assertNotIn(str(stage), skipped.stderr)


class Wow64StageTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.prefix = self.root / "prefix"
        self.wine = self.root / "wine"
        self.pe = self.root / "pe-x86"
        self.runtime_pe = self.root / "runtime-pe-x86"
        self.unix = self.root / "unix-arm64"
        self.mingw = self.root / "mingw-x86"
        for relative in (
            "drive_c/windows/system32",
            "drive_c/windows/syswow64",
        ):
            (self.prefix / relative).mkdir(parents=True)
        for relative in (
            "aarch64-unix",
            "aarch64-windows",
            "i386-windows",
            "x86_64-unix",
            "x86_64-windows",
        ):
            (self.wine / "lib/wine" / relative).mkdir(parents=True)
        (self.pe).mkdir()
        (self.runtime_pe).mkdir()
        (self.unix / "winemetal/unix").mkdir(parents=True)
        self.mingw.mkdir()
        make_x86_pe(self.pe / "d3d9.dll")
        make_x86_pe(self.runtime_pe / "winemetal_dxmt9.dll")
        make_arm64_macho(self.unix / "winemetal/unix/winemetal_dxmt9.so")
        make_x86_pe(self.mingw / "libc++.dll")
        make_x86_pe(self.mingw / "libunwind.dll")

    def tearDown(self) -> None:
        self.temp.cleanup()

    def run_installer(self, *, arch: str = "arm64") -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [
                "bash",
                str(INSTALLER),
                "--wow64-only",
                "--prefix",
                str(self.prefix),
                "--wine-root",
                str(self.wine),
                "--arch",
                arch,
                "--wow64-pe-build-dir",
                str(self.pe),
                "--wow64-runtime-pe-build-dir",
                str(self.runtime_pe),
                "--unix-build-dir",
                str(self.unix),
                "--wow64-mingw-bin-dir",
                str(self.mingw),
            ],
            check=False,
            capture_output=True,
            text=True,
        )

    def test_stages_arm64_unix_and_only_x86_wow64_payload(self) -> None:
        runtime_i386 = self.wine / "lib/wine/i386-windows"
        prefix_syswow64 = self.prefix / "drive_c/windows/syswow64"
        runtime_unix = self.wine / "lib/wine/aarch64-unix"
        (runtime_i386 / "d3d9.dll").write_bytes(b"original Hadron d3d9")
        (prefix_syswow64 / "d3d9.dll").write_bytes(b"prefix Hadron d3d9")
        (runtime_i386 / "winemetal_dxmt9.dll").write_bytes(b"original Hadron runtime")
        (prefix_syswow64 / "winemetal_dxmt9.dll").write_bytes(b"prefix Hadron runtime")
        (runtime_unix / "winemetal_dxmt9.so").write_bytes(b"older provider")
        (self.prefix / "drive_c/windows/system32/sentinel").write_bytes(b"system32")
        (self.wine / "lib/wine/aarch64-windows/sentinel").write_bytes(b"aarch64-windows")
        (self.wine / "lib/wine/x86_64-windows/sentinel").write_bytes(b"x64")

        result = self.run_installer()

        self.assertEqual(result.returncode, 0, msg=result.stderr)
        self.assertEqual((runtime_unix / "winemetal_dxmt9.so").read_bytes(), (self.unix / "winemetal/unix/winemetal_dxmt9.so").read_bytes())
        for target, source in (
            (prefix_syswow64 / "d3d9.dll", self.pe / "d3d9.dll"),
            (runtime_i386 / "d3d9.dll", self.pe / "d3d9.dll"),
            (prefix_syswow64 / "winemetal_dxmt9.dll", self.runtime_pe / "winemetal_dxmt9.dll"),
            (runtime_i386 / "winemetal_dxmt9.dll", self.runtime_pe / "winemetal_dxmt9.dll"),
            (prefix_syswow64 / "libc++.dll", self.mingw / "libc++.dll"),
            (prefix_syswow64 / "libunwind.dll", self.mingw / "libunwind.dll"),
        ):
            self.assertEqual(target.read_bytes(), source.read_bytes())
        self.assertEqual((prefix_syswow64 / "d3d9.dll.dxmt9-backup").read_bytes(), b"prefix Hadron d3d9")
        self.assertEqual((runtime_i386 / "d3d9.dll.dxmt9-backup").read_bytes(), b"original Hadron d3d9")
        self.assertEqual((prefix_syswow64 / "winemetal_dxmt9.dll.dxmt9-backup").read_bytes(), b"prefix Hadron runtime")
        self.assertEqual((runtime_i386 / "winemetal_dxmt9.dll.dxmt9-backup").read_bytes(), b"original Hadron runtime")
        self.assertEqual((runtime_unix / "winemetal_dxmt9.so.dxmt9-backup").read_bytes(), b"older provider")
        self.assertEqual((self.prefix / "drive_c/windows/system32/sentinel").read_bytes(), b"system32")
        self.assertEqual((self.wine / "lib/wine/aarch64-windows/sentinel").read_bytes(), b"aarch64-windows")
        self.assertEqual((self.wine / "lib/wine/x86_64-windows/sentinel").read_bytes(), b"x64")
        self.assertFalse((self.prefix / "drive_c/windows/system32/d3d9.dll").exists())
        self.assertFalse((self.wine / "lib/wine/x86_64-unix/winemetal_dxmt9.so").exists())

    def test_mis_arch_input_fails_before_any_staging(self) -> None:
        make_x86_pe(self.unix / "winemetal/unix/winemetal_dxmt9.so")

        result = self.run_installer()

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("expected an ARM64 Mach-O", result.stderr)
        self.assertFalse((self.wine / "lib/wine/aarch64-unix/winemetal_dxmt9.so").exists())
        self.assertFalse((self.prefix / "drive_c/windows/syswow64/d3d9.dll").exists())

    def test_non_pe_i686_runtime_dependency_fails_before_staging(self) -> None:
        (self.mingw / "libunwind.dll").write_bytes(b"wrong architecture")

        result = self.run_installer()

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("expected an x86 PE DLL", result.stderr)
        self.assertFalse((self.wine / "lib/wine/aarch64-unix/winemetal_dxmt9.so").exists())
        self.assertFalse((self.prefix / "drive_c/windows/syswow64/d3d9.dll").exists())

    def test_wrong_runtime_layout_fails_before_staging(self) -> None:
        (self.wine / "lib/wine/i386-windows").rmdir()

        result = self.run_installer()

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("wrong or incomplete ARM64 WoW64 Wine layout", result.stderr)
        self.assertFalse((self.wine / "lib/wine/aarch64-unix/winemetal_dxmt9.so").exists())
        self.assertFalse((self.prefix / "drive_c/windows/syswow64/d3d9.dll").exists())

    def test_rejects_non_arm64_arch_selection(self) -> None:
        result = self.run_installer(arch="x86_64")

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("--wow64-only requires --arch arm64", result.stderr)
        self.assertFalse((self.wine / "lib/wine/aarch64-unix/winemetal_dxmt9.so").exists())

    def test_rejects_foreign_prefix_before_writing_anything(self) -> None:
        make_x86_pe(self.prefix / "drive_c/windows/system32/ntdll.dll")
        result = self.run_installer()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("incompatible prefix", result.stderr)
        self.assertFalse((self.wine / "lib/wine/aarch64-unix/winemetal_dxmt9.so").exists())

    def test_stages_optional_d3d8_and_rejects_non_x86_d3d8(self) -> None:
        d3d8_dir = self.root / "pe-d3d8"
        d3d8_dir.mkdir()
        make_x86_pe(d3d8_dir / "d3d8.dll")
        runtime_i386 = self.wine / "lib/wine/i386-windows"
        prefix_syswow64 = self.prefix / "drive_c/windows/syswow64"
        (runtime_i386 / "d3d8.dll").write_bytes(b"orig-d3d8")
        (prefix_syswow64 / "d3d8.dll").write_bytes(b"prefix-d3d8")

        res = subprocess.run(
            [
                "bash",
                str(INSTALLER),
                "--wow64-only",
                "--prefix",
                str(self.prefix),
                "--wine-root",
                str(self.wine),
                "--arch",
                "arm64",
                "--wow64-pe-build-dir",
                str(self.pe),
                "--wow64-d3d8-pe-build-dir",
                str(d3d8_dir),
                "--wow64-runtime-pe-build-dir",
                str(self.runtime_pe),
                "--unix-build-dir",
                str(self.unix),
                "--wow64-mingw-bin-dir",
                str(self.mingw),
            ],
            check=False,
            capture_output=True,
            text=True,
        )
        self.assertEqual(res.returncode, 0, msg=res.stderr)
        self.assertEqual((runtime_i386 / "d3d8.dll").read_bytes(), (d3d8_dir / "d3d8.dll").read_bytes())
        self.assertEqual((prefix_syswow64 / "d3d8.dll").read_bytes(), (d3d8_dir / "d3d8.dll").read_bytes())
        self.assertEqual((runtime_i386 / "d3d8.dll.dxmt9-backup").read_bytes(), b"orig-d3d8")
        self.assertEqual((prefix_syswow64 / "d3d8.dll.dxmt9-backup").read_bytes(), b"prefix-d3d8")

        # Non-x86 d3d8.dll must fail before staging anything.
        bad_dir = self.root / "bad-d3d8"
        bad_dir.mkdir()
        (bad_dir / "d3d8.dll").write_bytes(b"not-an-x86-pe")
        (runtime_i386 / "d3d8.dll").unlink()
        bad = subprocess.run(
            [
                "bash",
                str(INSTALLER),
                "--wow64-only",
                "--prefix",
                str(self.prefix),
                "--wine-root",
                str(self.wine),
                "--arch",
                "arm64",
                "--wow64-pe-build-dir",
                str(self.pe),
                "--wow64-d3d8-pe-build-dir",
                str(bad_dir),
                "--wow64-runtime-pe-build-dir",
                str(self.runtime_pe),
                "--unix-build-dir",
                str(self.unix),
                "--wow64-mingw-bin-dir",
                str(self.mingw),
            ],
            check=False,
            capture_output=True,
            text=True,
        )
        self.assertNotEqual(bad.returncode, 0)
        self.assertIn("expected an x86 PE DLL", bad.stderr)
        self.assertFalse((runtime_i386 / "d3d8.dll").exists())


if __name__ == "__main__":
    unittest.main()
