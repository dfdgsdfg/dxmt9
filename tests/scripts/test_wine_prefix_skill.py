#!/usr/bin/env python3
"""Unit tests for agents/skills/wine-prefix/scripts/setup_prefix.py and SKILL.md."""

from __future__ import annotations

import importlib.util
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parents[2]
SCRIPT_PATH = REPO_ROOT / "agents/skills/wine-prefix/scripts/setup_prefix.py"
SKILL_MD = REPO_ROOT / "agents/skills/wine-prefix/SKILL.md"


def _load_module():
    spec = importlib.util.spec_from_file_location("setup_prefix", SCRIPT_PATH)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules["setup_prefix"] = mod
    spec.loader.exec_module(mod)
    return mod


sp = _load_module()


class WinePrefixSkillTests(unittest.TestCase):
    def _make_wine(self, root: Path, *, wid: str = "hadron-0.4.1", arch: str = "arm64", proto: str | None = None):
        return sp.WineEntry(
            id=wid,
            source="test",
            variant="test",
            path=root,
            metal_surface_protocol=proto if proto is not None else f"legacy-macdrv-symbols:{wid}",
            host_arch=arch,
        )

    def test_skill_frontmatter(self):
        text = SKILL_MD.read_text(encoding="utf-8")
        self.assertTrue(text.startswith("---\n"))
        parts = text.split("---\n", 2)
        self.assertGreaterEqual(len(parts), 3)
        fm = parts[1]
        self.assertIn("name: wine-prefix", fm)
        self.assertIn("description:", fm)

    def test_read_retina_mode(self):
        with tempfile.TemporaryDirectory() as td:
            reg = Path(td) / "user.reg"
            reg.write_text(
                '[Software\\\\Wine\\\\Other]\n"RetinaMode"="Y"\n\n'
                '[Software\\\\Wine\\\\Mac Driver] 123\n"RetinaMode"="N"\n',
                encoding="utf-8",
            )
            self.assertEqual(sp.read_retina_mode(reg), "N")
            reg.write_text('[Software\\\\Wine\\\\Mac Driver]\n"RetinaMode"="Y"\n', encoding="utf-8")
            self.assertEqual(sp.read_retina_mode(reg), "Y")
            reg.write_text('[Software\\\\Wine\\\\Other]\n"Foo"="Bar"\n', encoding="utf-8")
            self.assertIsNone(sp.read_retina_mode(reg))
            self.assertIsNone(sp.read_retina_mode(Path(td) / "missing.reg"))

    def test_discover_prefixes(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            p1 = root / "pfx1"
            p2 = root / "hadron-0.4.1" / "app-a"
            p3 = root / "empty"
            p1.mkdir(parents=True)
            p2.mkdir(parents=True)
            p3.mkdir(parents=True)
            (p1 / "user.reg").write_text("", encoding="utf-8")
            (p2 / "user.reg").write_text("", encoding="utf-8")
            self.assertEqual(sp.discover_prefixes(root), sorted([p1, p2]))

    def test_audit_prefix_pass_and_failures(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            wine_root = root / "wine"
            (wine_root / "lib/wine/aarch64-unix").mkdir(parents=True)
            (wine_root / "lib/wine/i386-windows").mkdir(parents=True)
            (wine_root / "lib/wine/aarch64-unix/winemetal_dxmt9.so").write_bytes(b"so")
            (wine_root / "lib/wine/i386-windows/d3d9.dll").write_bytes(b"d3d9-v1")
            (wine_root / "lib/wine/i386-windows/winemetal_dxmt9.dll").write_bytes(b"wm-v1")
            wine = self._make_wine(wine_root)

            pfx = root / "pfx"
            (pfx / "drive_c/windows/syswow64").mkdir(parents=True)
            (pfx / "dosdevices").mkdir(parents=True)
            (pfx / "drive_c/windows/syswow64/d3d9.dll").write_bytes(b"d3d9-v1")
            (pfx / "drive_c/windows/syswow64/winemetal_dxmt9.dll").write_bytes(b"wm-v1")
            (pfx / "user.reg").write_text(
                '[Software\\\\Wine\\\\Mac Driver]\n"RetinaMode"="N"\n', encoding="utf-8"
            )
            valid_dir = root / "game"
            valid_dir.mkdir()
            (pfx / "dosdevices/d:").symlink_to(valid_dir)

            with mock.patch.object(sp, "_codesign_valid", return_value=True):
                self.assertEqual(sp.audit_prefix(pfx, wine=wine, check_dxmt9=True), [])

            # RetinaMode mismatch
            (pfx / "user.reg").write_text(
                '[Software\\\\Wine\\\\Mac Driver]\n"RetinaMode"="Y"\n', encoding="utf-8"
            )
            # Broken symlink
            (pfx / "dosdevices/e:").symlink_to(root / "missing-target")
            # Mismatched d3d9.dll
            (pfx / "drive_c/windows/syswow64/d3d9.dll").write_bytes(b"d3d9-old")
            # winedxca.dll present without winedxca.so
            (pfx / "drive_c/windows/syswow64/winedxca.dll").write_bytes(b"dxca")

            with mock.patch.object(sp, "_codesign_valid", return_value=True):
                issues = sp.audit_prefix(pfx, wine=wine, check_dxmt9=True, check_dxca=True)
            joined = "\n".join(issues)
            self.assertIn("RetinaMode='Y'", joined)
            self.assertIn("broken drive symlink", joined)
            self.assertIn("sha256 mismatch for d3d9.dll", joined)
            self.assertIn("missing dxca unixlib", joined)

    def test_create_dry_run_arm64_and_reject_unsupported(self):
        with tempfile.TemporaryDirectory() as td:
            wine_root = Path(td) / "wine"
            wine_root.mkdir()
            good = self._make_wine(wine_root, wid="hadron-0.4.1", arch="arm64")
            bad = self._make_wine(wine_root, wid="broken-wine", arch="x86_64", proto="unsupported")

            from io import StringIO
            buf = StringIO()
            with mock.patch.object(sp, "_resolve_wine", return_value=good), \
                 mock.patch("sys.stdout", buf):
                rc = sp.main([
                    "create",
                    "--name", "app-d3d9-demo",
                    "--subdir-link", "Games/Demo",
                    "--stage-dxca",
                    "--d3dx9", "d3dx9_31.dll,d3dx9_35",
                    "--dry-run",
                    "--json",
                ])
            self.assertEqual(rc, 0)
            payload = json.loads(buf.getvalue())
            self.assertEqual(payload["retina_mode"], "N")
            self.assertTrue(payload["stage_dxca"])
            self.assertEqual(payload["d3dx9"], ["d3dx9_31.dll", "d3dx9_35.dll"])
            self.assertIn("--wow64-only", payload["stage_dxmt9_cmd"])
            self.assertTrue(payload["subdir_link"].endswith("drive_c/Games/Demo"))

            with mock.patch.object(sp, "_resolve_wine", return_value=bad):
                rc_bad = sp.main(["create", "--name", "app-d3d9-demo", "--dry-run"])
            self.assertEqual(rc_bad, 1)

    def test_enforce_retina_dry_run(self):
        with tempfile.TemporaryDirectory() as td:
            pfx = Path(td) / "pfx"
            pfx.mkdir()
            (pfx / "user.reg").write_text('[Software\\\\Wine\\\\Mac Driver]\n"RetinaMode"="Y"\n', encoding="utf-8")
            wine = self._make_wine(Path(td) / "wine")
            from io import StringIO
            buf = StringIO()
            with mock.patch.object(sp, "_resolve_wine", return_value=wine), \
                 mock.patch("sys.stdout", buf):
                rc = sp.main(["enforce-retina", "--prefix", str(pfx), "--dry-run"])
            self.assertEqual(rc, 0)
            self.assertIn("WOULD_SET", buf.getvalue())
            self.assertEqual(sp.read_retina_mode(pfx / "user.reg"), "Y")


if __name__ == "__main__":
    unittest.main()
