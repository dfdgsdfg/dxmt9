#!/usr/bin/env python3
"""Tests for NotProton plugin manifests, package_notproton.py, and installers."""

from __future__ import annotations

import hashlib
import json
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "scripts" / "tools"))

import package_notproton  # noqa: E402
from stamp_wine_builtin import WINE_BUILTIN_SIGNATURE, has_wine_builtin_signature  # noqa: E402

PACKAGE_APP_LOCAL_SCRIPT = REPO_ROOT / "scripts" / "tools" / "package_app_local.py"
PACKAGE_NOTPROTON_SCRIPT = REPO_ROOT / "scripts" / "tools" / "package_notproton.py"
VOLATILE_CHECK_SCRIPT = REPO_ROOT / "scripts" / "tools" / "stamp_volatile_metadata.py"
INSTALL_SH = REPO_ROOT / "packaging" / "install.sh"
INSTALL_NOTPROTON_SH = REPO_ROOT / "packaging" / "notproton" / "install-notproton.sh"
NOTPROTON_PLUGIN_CONF = REPO_ROOT / "packaging" / "notproton" / "dxmt9.conf"
NOTPROTON_VARIANT_CONF = REPO_ROOT / "packaging" / "notproton" / "dxmt9-bridge.conf"


def make_minimal_pe(payload: bytes = b"", *, builtin_stamp: bool = False, e_lfanew: int = 0x80) -> bytes:
    buf = bytearray(max(e_lfanew + 0x40, 0x100))
    buf[0:2] = b"MZ"
    struct.pack_into("<I", buf, 0x3C, e_lfanew)
    if builtin_stamp:
        buf[0x40:0x60] = WINE_BUILTIN_SIGNATURE
    buf[e_lfanew : e_lfanew + 4] = b"PE\x00\x00"
    return bytes(buf) + payload


class NotProtonPackagingTests(unittest.TestCase):
    def test_notproton_conf_schema_compliance(self) -> None:
        # Validate packaging/notproton/{dxmt9.conf,dxmt9-bridge.conf} against NotProton conf.c rules.
        plugin_fields = {
            "label": 1, "description": 1, "description_on": 16, "section": 1, "on": 1, "off": 1,
            "depends": 1, "requires": 4, "inject": 1, "env": 16, "overrides": 1, "stage": 1,
            "stage32": 1, "compatible_with": 8, "tools": 8, "type": 1, "choice": 16, "min": 1,
            "max": 1, "step": 1, "default": 1, "suffix": 1, "hide_crossover": 1, "apps": 128,
            "patch": 16, "variants": 8, "group": 1, "improves": 128, "needed_for": 128,
            "launcher": 1, "launch": 16, "present": 16, "prelaunch": 1, "postexit": 1, "name": 1,
            "graphics_backends": 1, "processes": 8, "open": 4, "run": 4, "button": 4, "missing": 4,
        }
        variant_fields = {"label": 1, "variant": 1, "src": 1, "dst": 1, "build": 8, "remove": 32, "apps": 16}

        def parse_conf(path: Path, is_variant: bool) -> dict[str, list[tuple[str, str]]]:
            records: dict[str, list[tuple[str, str]]] = {}
            cur_id: str | None = None
            allowed = variant_fields if is_variant else plugin_fields
            for raw_line in path.read_text(encoding="utf-8").splitlines():
                self.assertLess(len(raw_line), 2048)
                self.assertNotIn("\t", raw_line)
                line = raw_line.strip()
                if not line or line.startswith("#"):
                    continue
                if line.startswith("[") and line.endswith("]"):
                    cur_id = line[1:-1].strip()
                    if is_variant:
                        self.assertRegex(cur_id, r"^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$")
                    else:
                        self.assertRegex(cur_id, r"^NOTPROTON_[A-Z0-9_]+$")
                        self.assertLess(len(cur_id), 192)
                    self.assertNotIn(cur_id, records)
                    records[cur_id] = []
                    continue
                self.assertIsNotNone(cur_id, msg=f"field before section header: {line}")
                k, sep, v = line.partition("=")
                self.assertEqual(sep, "=", msg=f"missing '=' in {line}")
                k = k.strip()
                v = v.strip()
                self.assertIn(k, allowed, msg=f"unknown field {k!r} in {path.name}")
                self.assertTrue(v, msg=f"empty value for {k!r} in {cur_id}")
                records[cur_id].append((k, v))
            for rec_id, kvs in records.items():
                counts: dict[str, int] = {}
                for k, _ in kvs:
                    counts[k] = counts.get(k, 0) + 1
                    self.assertLessEqual(counts[k], allowed[k], msg=f"too many {k} in {rec_id}")
                if is_variant:
                    self.assertIn("src", counts)
                    self.assertIn("dst", counts)
                    dst = dict(kvs)["dst"]
                    self.assertFalse(dst.startswith("/") or ".." in dst)
                else:
                    self.assertIn("label", counts)
                    kv_map = dict(kvs)
                    if kv_map.get("type") == "choice":
                        choices = [val.split("=", 1)[0].strip() for fk, val in kvs if fk == "choice"]
                        self.assertTrue(choices, msg=f"choice record {rec_id} missing choices")
                        if "default" in kv_map:
                            self.assertIn(kv_map["default"], choices)
            return records

        v_recs = parse_conf(NOTPROTON_VARIANT_CONF, is_variant=True)
        p_recs = parse_conf(NOTPROTON_PLUGIN_CONF, is_variant=False)
        self.assertIn("dxmt9-bridge", v_recs)
        self.assertIn("NOTPROTON_DXMT9", p_recs)
        self.assertIn("NOTPROTON_DXMT9_D3D8", p_recs)
        for rec_id, kvs in p_recs.items():
            for fk, fv in kvs:
                if fk == "variants":
                    self.assertIn(fv, v_recs)
                if fk == "depends":
                    self.assertIn(fv, p_recs)
                if fk in ("stage", "stage32", "requires"):
                    self.assertFalse(fv.startswith("/") or ".." in fv)
        self.assertEqual(dict(p_recs["NOTPROTON_DXMT9"])["overrides"], "winemetal_dxmt9=b;d3d9=n,b")
        self.assertEqual(dict(p_recs["NOTPROTON_DXMT9_D3D8"])["overrides"], "d3d8=n,b")

    def test_package_notproton_from_build_dirs_and_install_notproton_sh(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            u_arm64 = root / "u-arm64"
            u_x64 = root / "u-x64"
            for ud, tag in ((u_arm64, b"FAKE-SO-ARM64"), (u_x64, b"FAKE-SO-X64")):
                so_dir = ud / "src" / "winemetal" / "unix"
                so_dir.mkdir(parents=True)
                (so_dir / "winemetal_dxmt9.so").write_bytes(tag)
                (ud / "dxmt9_bridge_ops.generated.h").write_text("abi-v1\n", encoding="utf-8")

            pe_x86 = root / "pe-x86-builtin"
            pe_x64 = root / "pe-x64-builtin"
            pe_a64x = root / "pe-a64x-builtin"
            for pdir, tag in ((pe_x86, b"X86"), (pe_x64, b"X64"), (pe_a64x, b"A64X")):
                pdir.mkdir(parents=True, exist_ok=True)
                (pdir / "dxmt9_bridge_ops.generated.h").write_text("abi-v1\n", encoding="utf-8")
                wm = pdir / "src" / "winemetal" / "winemetal_dxmt9.dll"
                wm.parent.mkdir(parents=True, exist_ok=True)
                wm.write_bytes(make_minimal_pe(tag + b"-WM", builtin_stamp=True))
                d3d9 = pdir / "src" / "win32" / "d3d9.dll"
                d3d9.parent.mkdir(parents=True, exist_ok=True)
                d3d9.write_bytes(make_minimal_pe(tag + b"-D3D9", builtin_stamp=True))
            d3d8 = pe_x86 / "src" / "d3d8" / "d3d8.dll"
            d3d8.parent.mkdir(parents=True, exist_ok=True)
            d3d8.write_bytes(make_minimal_pe(b"X86-D3D8", builtin_stamp=True))

            mingw_x86 = root / "mingw-x86"
            mingw_x64 = root / "mingw-x64"
            for mdir, tag in ((mingw_x86, b"X86"), (mingw_x64, b"X64")):
                mdir.mkdir(parents=True)
                (mdir / "libc++.dll").write_bytes(tag + b"-LIBCXX")
                (mdir / "libunwind.dll").write_bytes(tag + b"-UNWIND")

            np_out = root / "dxmt9-v0.3.1-notproton"
            proc = subprocess.run(
                [
                    sys.executable,
                    str(PACKAGE_NOTPROTON_SCRIPT),
                    "--out", str(np_out),
                    "--unix-arm64", str(u_arm64),
                    "--unix-x64", str(u_x64),
                    "--pe-x86-builtin", str(pe_x86),
                    "--pe-x64-builtin", str(pe_x64),
                    "--pe-arm64x-builtin", str(pe_a64x),
                    "--x86-mingw-bin-dir", str(mingw_x86),
                    "--x64-mingw-bin-dir", str(mingw_x64),
                    "--version", "0.3.1",
                    "--require-d3d8",
                    "--tarball",
                    "--zip",
                    "--skip-install-name-audit",
                ],
                text=True,
                capture_output=True,
                check=False,
            )
            self.assertEqual(proc.returncode, 0, msg=proc.stderr)

            manifest = json.loads((np_out / "manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["kind"], "notproton-plugin")
            self.assertEqual(manifest["name"], "dxmt9")
            self.assertEqual(manifest["version"], "0.3.1")
            self.assertEqual(manifest["arches"]["unix"], ["aarch64-unix", "x86_64-unix"])
            self.assertEqual(manifest["arches"]["bridge_pe"], ["i386-windows", "x86_64-windows", "aarch64-windows"])
            self.assertEqual(manifest["arches"]["stage_pe"], ["i386-windows", "x86_64-windows"])
            self.assertEqual(manifest["groups"], ["d3d9", "d3d8"])
            self.assertIn("bridge_abi_hash", manifest)

            for rel, meta in manifest["files"].items():
                self.assertEqual(hashlib.sha256((np_out / rel).read_bytes()).hexdigest(), meta["sha256"])

            self.assertTrue((root / "dxmt9-v0.3.1-notproton.tar.gz").is_file())
            self.assertTrue((root / "dxmt9-v0.3.1-notproton.tar.gz.sha256").is_file())
            self.assertTrue((root / "dxmt9-v0.3.1-notproton.zip").is_file())
            self.assertTrue((root / "dxmt9-v0.3.1-notproton.zip.sha256").is_file())

            # Bridge winemetal_dxmt9.dll MUST preserve Wine builtin signature.
            for barch in ("i386-windows", "x86_64-windows", "aarch64-windows"):
                bridge_wm = np_out / "dxmt9" / "bridge" / barch / "winemetal_dxmt9.dll"
                self.assertTrue(has_wine_builtin_signature(bridge_wm))

            # Staged d3d9.dll and d3d8.dll MUST have 0x40..0x60 zeroed while preserving PE header and payload.
            for sarch, tag in (("i386-windows", b"X86"), ("x86_64-windows", b"X64")):
                staged_d3d9 = (np_out / "dxmt9" / "d3d9" / sarch / "d3d9.dll").read_bytes()
                self.assertEqual(staged_d3d9[0:2], b"MZ")
                self.assertEqual(staged_d3d9[0x40:0x60], b"\x00" * 32)
                self.assertEqual(staged_d3d9[0x80:0x84], b"PE\x00\x00")
                self.assertTrue(staged_d3d9.endswith(tag + b"-D3D9"))
                self.assertEqual((np_out / "dxmt9" / "d3d9" / sarch / "libc++.dll").read_bytes(), tag + b"-LIBCXX")
                self.assertEqual((np_out / "dxmt9" / "d3d9" / sarch / "libunwind.dll").read_bytes(), tag + b"-UNWIND")

            staged_d3d8 = (np_out / "dxmt9" / "d3d8" / "i386-windows" / "d3d8.dll").read_bytes()
            self.assertEqual(staged_d3d8[0x40:0x60], b"\x00" * 32)
            self.assertEqual(staged_d3d8[0x80:0x84], b"PE\x00\x00")
            self.assertTrue(staged_d3d8.endswith(b"X86-D3D8"))

            # install-notproton.sh roundtrip + unmarked dir guard.
            np_home = root / "np-home"
            p_in = subprocess.run(
                ["sh", str(np_out / "install-notproton.sh"), "--notproton-dir", str(np_home)],
                text=True,
                capture_output=True,
                check=False,
            )
            self.assertEqual(p_in.returncode, 0, msg=p_in.stderr)
            self.assertTrue((np_home / "plugins" / "dxmt9.conf").is_file())
            self.assertTrue((np_home / "variants" / "dxmt9-bridge.conf").is_file())
            self.assertTrue((np_home / "dxmt9" / ".dxmt9-notproton").is_file())
            self.assertTrue((np_home / "dxmt9" / "bridge" / "aarch64-unix" / "winemetal_dxmt9.so").is_file())

            p_un = subprocess.run(
                ["sh", str(np_out / "install-notproton.sh"), "--notproton-dir", str(np_home), "--uninstall"],
                text=True,
                capture_output=True,
                check=False,
            )
            self.assertEqual(p_un.returncode, 0, msg=p_un.stderr)
            self.assertFalse((np_home / "plugins" / "dxmt9.conf").exists())
            self.assertFalse((np_home / "variants" / "dxmt9-bridge.conf").exists())
            self.assertFalse((np_home / "dxmt9").exists())

            (np_home / "dxmt9").mkdir(parents=True)
            (np_home / "dxmt9" / "keep.txt").write_text("user", encoding="utf-8")
            self.assertNotEqual(
                subprocess.run(
                    ["sh", str(np_out / "install-notproton.sh"), "--notproton-dir", str(np_home)],
                    capture_output=True,
                ).returncode,
                0,
            )
            self.assertTrue((np_home / "dxmt9" / "keep.txt").is_file())

    def test_package_notproton_rejects_unstamped_bridge_dll(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            u_x64 = root / "u-x64"
            (u_x64 / "src" / "winemetal" / "unix").mkdir(parents=True)
            (u_x64 / "src" / "winemetal" / "unix" / "winemetal_dxmt9.so").write_bytes(b"FAKE-SO")
            (u_x64 / "dxmt9_bridge_ops.generated.h").write_text("abi-v1\n", encoding="utf-8")

            pe_x64 = root / "pe-x64"
            pe_x64.mkdir(parents=True, exist_ok=True)
            (pe_x64 / "dxmt9_bridge_ops.generated.h").write_text("abi-v1\n", encoding="utf-8")
            (pe_x64 / "src" / "winemetal").mkdir(parents=True)
            (pe_x64 / "src" / "winemetal" / "winemetal_dxmt9.dll").write_bytes(
                make_minimal_pe(b"NO-STAMP", builtin_stamp=False)
            )
            (pe_x64 / "src" / "win32").mkdir(parents=True)
            (pe_x64 / "src" / "win32" / "d3d9.dll").write_bytes(
                make_minimal_pe(b"D3D9", builtin_stamp=True)
            )

            proc = subprocess.run(
                [
                    sys.executable,
                    str(PACKAGE_NOTPROTON_SCRIPT),
                    "--out", str(root / "out"),
                    "--unix-arm64", str(root / "missing-u-arm64"),
                    "--unix-x64", str(u_x64),
                    "--pe-x86-builtin", str(root / "missing-x86"),
                    "--pe-x64-builtin", str(pe_x64),
                    "--pe-arm64x-builtin", str(root / "missing-a64x"),
                    "--skip-install-name-audit",
                ],
                text=True,
                capture_output=True,
                check=False,
            )
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("missing Wine builtin DLL signature", proc.stderr)

    def _create_app_local_bundle(self, root: Path, name: str, *, mode: str) -> Path:
        bundle = root / name
        (bundle / "notproton").mkdir(parents=True)
        shutil.copy2(NOTPROTON_PLUGIN_CONF, bundle / "notproton" / "dxmt9.conf")
        shutil.copy2(NOTPROTON_VARIANT_CONF, bundle / "notproton" / "dxmt9-bridge.conf")
        shutil.copy2(INSTALL_SH, bundle / "install.sh")

        if mode in ("universal", "x86_64"):
            u64 = bundle / "unix" / "x86_64-unix" / "winemetal_dxmt9.so"
            u64.parent.mkdir(parents=True, exist_ok=True)
            u64.write_bytes(b"FAKE-SO-X64")
            b64 = bundle / "builtin" / "x86_64-windows"
            b64.mkdir(parents=True, exist_ok=True)
            (b64 / "d3d9.dll").write_bytes(make_minimal_pe(b"X64-D3D9", builtin_stamp=True))
            (b64 / "winemetal_dxmt9.dll").write_bytes(make_minimal_pe(b"X64-WM", builtin_stamp=True))
            p64 = bundle / "pe" / "x64"
            p64.mkdir(parents=True, exist_ok=True)
            (p64 / "libc++.dll").write_bytes(b"X64-LIBCXX")
            (p64 / "libunwind.dll").write_bytes(b"X64-UNWIND")

        if mode in ("universal", "arm64"):
            ua = bundle / "unix" / "aarch64-unix" / "winemetal_dxmt9.so"
            ua.parent.mkdir(parents=True, exist_ok=True)
            ua.write_bytes(b"FAKE-SO-ARM64")
            ba = bundle / "builtin" / "aarch64-windows"
            ba.mkdir(parents=True, exist_ok=True)
            (ba / "d3d9.dll").write_bytes(make_minimal_pe(b"A64X-D3D9", builtin_stamp=True))
            (ba / "winemetal_dxmt9.dll").write_bytes(make_minimal_pe(b"A64X-WM", builtin_stamp=True))

        b86 = bundle / "builtin" / "i386-windows"
        b86.mkdir(parents=True, exist_ok=True)
        (b86 / "d3d9.dll").write_bytes(make_minimal_pe(b"X86-D3D9", builtin_stamp=True))
        (b86 / "winemetal_dxmt9.dll").write_bytes(make_minimal_pe(b"X86-WM", builtin_stamp=True))
        (b86 / "d3d8.dll").write_bytes(make_minimal_pe(b"X86-D3D8", builtin_stamp=True))
        p86 = bundle / "pe" / "x86"
        p86.mkdir(parents=True, exist_ok=True)
        (p86 / "libc++.dll").write_bytes(b"X86-LIBCXX")
        (p86 / "libunwind.dll").write_bytes(b"X86-UNWIND")

        (bundle / "dxmt9-deploy.json").write_text(
            json.dumps({"schema": 2, "version": "0.3.1", "bridge_abi_hash": "deadbeef"}) + "\n",
            encoding="utf-8",
        )
        return bundle

    def test_package_app_local_from_bundle_and_install_sh_notproton(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # 1. Verify package_app_local.py includes notproton/*.conf.
            u_x64 = root / "unix-x64" / "src"
            (u_x64 / "winemetal" / "unix").mkdir(parents=True)
            (u_x64 / "winemetal" / "unix" / "winemetal_dxmt9.so").write_bytes(b"FAKE-SO-X64")
            (u_x64.parent / "dxmt9_bridge_ops.generated.h").write_text("abi-v1\n", encoding="utf-8")

            p_x64 = root / "pe-x64" / "src"
            p_x86 = root / "pe-x86" / "src"
            b_x64 = root / "bi-x64" / "src"
            b_x86 = root / "bi-x86" / "src"
            for base, has_d3d8, stamp in ((p_x64, False, False), (p_x86, True, False), (b_x64, False, True), (b_x86, True, True)):
                base.parent.mkdir(parents=True, exist_ok=True)
                (base.parent / "dxmt9_bridge_ops.generated.h").write_text("abi-v1\n", encoding="utf-8")
                (base / "win32").mkdir(parents=True)
                (base / "winemetal").mkdir(parents=True)
                (base / "win32" / "d3d9.dll").write_bytes(make_minimal_pe(b"D3D9", builtin_stamp=stamp))
                (base / "winemetal" / "winemetal_dxmt9.dll").write_bytes(make_minimal_pe(b"WM", builtin_stamp=stamp))
                if has_d3d8:
                    (base / "d3d8").mkdir(parents=True)
                    (base / "d3d8" / "d3d8.dll").write_bytes(make_minimal_pe(b"D3D8", builtin_stamp=stamp))

            std_bundle = root / "std-bundle"
            p_pkg = subprocess.run(
                [
                    sys.executable,
                    str(PACKAGE_APP_LOCAL_SCRIPT),
                    "--clean",
                    "--arch", "both",
                    "--include-crossover-builtin",
                    "--require-d3d8",
                    "--x64-pe-build-dir", str(p_x64),
                    "--x86-pe-build-dir", str(p_x86),
                    "--x64-builtin-pe-build-dir", str(b_x64),
                    "--x86-builtin-pe-build-dir", str(b_x86),
                    "--unix-build-dir", str(u_x64),
                    "--unix-arch", "x86_64-unix",
                    "--x64-mingw-bin-dir", str(root / "missing-x64-mingw"),
                    "--x86-mingw-bin-dir", str(root / "missing-x86-mingw"),
                    "--version", "0.3.1",
                    "--output-dir", str(std_bundle),
                ],
                text=True,
                capture_output=True,
                check=False,
            )
            self.assertEqual(p_pkg.returncode, 0, msg=p_pkg.stderr)
            self.assertTrue((std_bundle / "notproton" / "dxmt9.conf").is_file())
            self.assertTrue((std_bundle / "notproton" / "dxmt9-bridge.conf").is_file())

            # 2. Verify package_notproton.py --from-bundle on std_bundle.
            np_from_b = root / "np-from-bundle"
            p_fb = subprocess.run(
                [
                    sys.executable,
                    str(PACKAGE_NOTPROTON_SCRIPT),
                    "--from-bundle", str(std_bundle),
                    "--out", str(np_from_b),
                    "--require-d3d8",
                    "--skip-install-name-audit",
                ],
                text=True,
                capture_output=True,
                check=False,
            )
            self.assertEqual(p_fb.returncode, 0, msg=p_fb.stderr)
            fb_manifest = json.loads((np_from_b / "manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(fb_manifest["version"], "0.3.1")
            self.assertTrue(has_wine_builtin_signature(np_from_b / "dxmt9" / "bridge" / "i386-windows" / "winemetal_dxmt9.dll"))
            self.assertEqual((np_from_b / "dxmt9" / "d3d9" / "x86_64-windows" / "d3d9.dll").read_bytes()[0x40:0x60], b"\x00" * 32)
            self.assertEqual((np_from_b / "dxmt9" / "d3d8" / "i386-windows" / "d3d8.dll").read_bytes()[0x40:0x60], b"\x00" * 32)

            # 3. Exercise install.sh --notproton across universal, x86_64, and arm64 bundle shapes.
            for mode in ("universal", "x86_64", "arm64"):
                bundle = self._create_app_local_bundle(root, f"bundle-{mode}", mode=mode)
                np_home = root / f"np-{mode}"
                p_in = subprocess.run(
                    ["sh", str(bundle / "install.sh"), "--notproton", "--notproton-dir", str(np_home)],
                    text=True,
                    capture_output=True,
                    check=False,
                )
                self.assertEqual(p_in.returncode, 0, msg=f"{mode}: {p_in.stderr}")
                self.assertTrue((np_home / "plugins" / "dxmt9.conf").is_file())
                self.assertTrue((np_home / "variants" / "dxmt9-bridge.conf").is_file())
                self.assertTrue((np_home / "dxmt9" / ".dxmt9-notproton").is_file())
                self.assertTrue(has_wine_builtin_signature(np_home / "dxmt9" / "bridge" / "i386-windows" / "winemetal_dxmt9.dll"))
                self.assertEqual((np_home / "dxmt9" / "d3d9" / "i386-windows" / "d3d9.dll").read_bytes()[0x40:0x60], b"\x00" * 32)
                self.assertEqual((np_home / "dxmt9" / "d3d9" / "i386-windows" / "libc++.dll").read_bytes(), b"X86-LIBCXX")
                staged_x64 = (np_home / "dxmt9" / "d3d9" / "x86_64-windows" / "d3d9.dll").read_bytes()
                self.assertEqual(staged_x64[0x40:0x60], b"\x00" * 32)
                if mode == "arm64":
                    self.assertTrue(staged_x64.endswith(b"A64X-D3D9"))
                    self.assertFalse((np_home / "dxmt9" / "d3d9" / "x86_64-windows" / "libc++.dll").exists())
                else:
                    self.assertTrue(staged_x64.endswith(b"X64-D3D9"))
                    self.assertEqual((np_home / "dxmt9" / "d3d9" / "x86_64-windows" / "libc++.dll").read_bytes(), b"X64-LIBCXX")
                self.assertEqual((np_home / "dxmt9" / "d3d8" / "i386-windows" / "d3d8.dll").read_bytes()[0x40:0x60], b"\x00" * 32)

                p_un = subprocess.run(
                    ["sh", str(bundle / "install.sh"), "--notproton", "--notproton-dir", str(np_home), "--uninstall"],
                    text=True,
                    capture_output=True,
                    check=False,
                )
                self.assertEqual(p_un.returncode, 0, msg=f"{mode}: {p_un.stderr}")
                self.assertFalse((np_home / "dxmt9").exists())

            # 4. --d3d8 off skips d3d8.dll; unmarked dir refuses overwrite.
            u_bundle = root / "bundle-universal"
            np_nod3d8 = root / "np-nod3d8"
            p_off = subprocess.run(
                ["sh", str(u_bundle / "install.sh"), "--notproton", "--notproton-dir", str(np_nod3d8), "--d3d8", "off"],
                text=True,
                capture_output=True,
                check=False,
            )
            self.assertEqual(p_off.returncode, 0, msg=p_off.stderr)
            self.assertFalse((np_nod3d8 / "dxmt9" / "d3d8").exists())

            np_unmarked = root / "np-unmarked"
            (np_unmarked / "dxmt9").mkdir(parents=True)
            (np_unmarked / "dxmt9" / "keep.txt").write_text("user", encoding="utf-8")
            self.assertNotEqual(
                subprocess.run(
                    ["sh", str(u_bundle / "install.sh"), "--notproton", "--notproton-dir", str(np_unmarked)],
                    capture_output=True,
                ).returncode,
                0,
            )
            self.assertTrue((np_unmarked / "dxmt9" / "keep.txt").is_file())

    def test_strip_builtin_preserves_volatile_metadata(self) -> None:
        built_d3d9 = REPO_ROOT / "build-win32-x86-builtin" / "src" / "win32" / "d3d9.dll"
        if not built_d3d9.is_file():
            self.skipTest("build-win32-x86-builtin/src/win32/d3d9.dll not present")

        self.assertTrue(has_wine_builtin_signature(built_d3d9))
        with tempfile.TemporaryDirectory() as tmp:
            stripped = Path(tmp) / "d3d9.dll"
            package_notproton.strip_wine_builtin_stamp(built_d3d9, stripped)
            self.assertFalse(has_wine_builtin_signature(stripped))
            raw_orig = built_d3d9.read_bytes()
            raw_stripped = stripped.read_bytes()
            self.assertEqual(len(raw_orig), len(raw_stripped))
            self.assertEqual(raw_stripped[0:0x40], raw_orig[0:0x40])
            self.assertEqual(raw_stripped[0x40:0x60], b"\x00" * 32)
            self.assertEqual(raw_stripped[0x60:], raw_orig[0x60:])
            proc = subprocess.run(
                [sys.executable, str(VOLATILE_CHECK_SCRIPT), "--check", str(stripped)],
                text=True,
                capture_output=True,
                check=False,
            )
            self.assertEqual(proc.returncode, 0, msg=proc.stderr)


if __name__ == "__main__":
    unittest.main()
