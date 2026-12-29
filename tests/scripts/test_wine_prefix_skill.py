#!/usr/bin/env python3
"""Unit tests for agents/skills/wine-prefix/scripts/setup_prefix.py and SKILL.md."""

from __future__ import annotations

import importlib.util
import json
import os
import subprocess
import sys
import tempfile
import unittest
from dataclasses import replace
from io import StringIO
from pathlib import Path
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))
SCRIPT_PATH = REPO_ROOT / "agents/skills/wine-prefix/scripts/setup_prefix.py"
SKILL_MD = REPO_ROOT / "agents/skills/wine-prefix/SKILL.md"

from scripts.wine import bootstrap_prefix as bp  # noqa: E402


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
        for token in ("APFS Copy-on-Write", "_base", "init-base", "--clone-game", "--no-cow"):
            self.assertIn(token, text)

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
            buf = StringIO()
            with mock.patch.object(sp, "_resolve_wine", return_value=wine), \
                 mock.patch("sys.stdout", buf):
                rc = sp.main(["enforce-retina", "--prefix", str(pfx), "--dry-run"])
            self.assertEqual(rc, 0)
            self.assertIn("WOULD_SET", buf.getvalue())
            self.assertEqual(sp.read_retina_mode(pfx / "user.reg"), "Y")

    def _make_fake_wine_root(self, root: Path, *, wid: str = "hadron-0.4.1", arch: str = "arm64", version: str = "1.0"):
        wine_root = root / f"wine-{wid}"
        (wine_root / "bin").mkdir(parents=True, exist_ok=True)
        for tool in ("wine", "wineserver"):
            p = wine_root / "bin" / tool
            p.write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
            p.chmod(0o755)
        return sp.WineEntry(
            id=wid,
            source="test",
            variant="test",
            version=version,
            path=wine_root,
            metal_surface_protocol=f"legacy-macdrv-symbols:{wid}",
            host_arch=arch,
        )

    def _make_fake_wine_runner(self, *, fail_wineboot: bool = False):
        real_run = subprocess.run
        wineboot_calls: list[Path] = []
        reg_add_calls: list[tuple[Path, str]] = []
        wineserver_calls: list[Path] = []

        def fake_run(cmd, *args, **kwargs):
            if cmd and cmd[0] == "/bin/cp":
                return real_run(cmd, *args, **kwargs)
            env = kwargs.get("env") or {}
            pfx = Path(env["WINEPREFIX"]) if "WINEPREFIX" in env else None
            if len(cmd) >= 3 and cmd[1] == "wineboot" and cmd[2] == "--init":
                assert pfx is not None
                wineboot_calls.append(pfx)
                if fail_wineboot:
                    return subprocess.CompletedProcess(cmd, 1, stdout="", stderr="boom")
                pfx.mkdir(parents=True, exist_ok=True)
                (pfx / "drive_c/windows/syswow64").mkdir(parents=True, exist_ok=True)
                (pfx / "drive_c/windows/syswow64/winemetal_dxmt9.dll").write_bytes(b"wm")
                (pfx / "drive_c/windows/syswow64/winedxca.dll").write_bytes(b"dxca")
                (pfx / "dosdevices").mkdir(parents=True, exist_ok=True)
                c_link = pfx / "dosdevices/c:"
                if not c_link.exists() and not c_link.is_symlink():
                    c_link.symlink_to("../drive_c")
                z_link = pfx / "dosdevices/z:"
                if not z_link.exists() and not z_link.is_symlink():
                    z_link.symlink_to("/")
                (pfx / "system.reg").write_text("WINE REGISTRY Version 2\n", encoding="utf-8")
                (pfx / "user.reg").write_text("WINE REGISTRY Version 2\n", encoding="utf-8")
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            if len(cmd) >= 8 and cmd[1] == "reg" and cmd[2] == "add":
                assert pfx is not None
                val = cmd[cmd.index("/d") + 1]
                reg_add_calls.append((pfx, val))
                (pfx / "user.reg").write_text(
                    f'[Software\\\\Wine\\\\Mac Driver]\n"RetinaMode"="{val}"\n',
                    encoding="utf-8",
                )
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            if cmd and Path(cmd[0]).name == "wineserver" and "-w" in cmd:
                if pfx is not None:
                    wineserver_calls.append(pfx)
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
            return real_run(cmd, *args, **kwargs)

        return fake_run, wineboot_calls, reg_add_calls, wineserver_calls

    def test_base_prefix_for_and_is_base_prefix(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            arm_wine = self._make_wine(root / "arm", wid="hadron-0.4.1", arch="arm64")
            x64_wine = self._make_wine(root / "x64", wid="sikarugir-cx-24.0.7", arch="x86_64")
            arm_base = bp.base_prefix_for(arm_wine)
            x64_base = bp.base_prefix_for(x64_wine)
            self.assertEqual(arm_base, bp.PREFIXES_ROOT / "hadron-0.4.1" / "_base")
            self.assertEqual(x64_base, bp.PREFIXES_ROOT / "_base-sikarugir-cx-24.0.7")
            self.assertTrue(bp.is_base_prefix(arm_base))
            self.assertTrue(bp.is_base_prefix(x64_base))
            marked = root / "custom-template"
            marked.mkdir()
            self.assertFalse(bp.is_base_prefix(marked))
            (marked / bp.BASE_PREFIX_MARKER).write_text("{}", encoding="utf-8")
            self.assertTrue(bp.is_base_prefix(marked))

    def test_clone_dir_apfs_cow_real_and_fallback(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td).resolve()
            src = root / "src"
            src.mkdir()
            (src / "data.txt").write_text("original", encoding="utf-8")
            (src / "link").symlink_to("data.txt")
            dst = root / "dst"

            if sys.platform == "darwin" and bp.is_apfs_path(root):
                method = bp.clone_dir_apfs_cow(src, dst)
                self.assertEqual(method, "apfs-cow")
                self.assertNotEqual(os.stat(src).st_ino, os.stat(dst).st_ino)
                self.assertTrue((dst / "link").is_symlink())
                self.assertEqual(os.readlink(dst / "link"), "data.txt")
                (dst / "data.txt").write_text("mutated", encoding="utf-8")
                self.assertEqual((src / "data.txt").read_text(encoding="utf-8"), "original")

            dst_fail = root / "dst_fail"
            with mock.patch.object(bp, "supports_apfs_cow", return_value=False):
                with self.assertRaises(RuntimeError):
                    bp.clone_dir_apfs_cow(src, dst_fail, allow_copy_fallback=False)
                self.assertFalse(dst_fail.exists())
                method_fb = bp.clone_dir_apfs_cow(src, dst_fail, allow_copy_fallback=True)
                self.assertEqual(method_fb, "copy-fallback")
                self.assertTrue((dst_fail / "link").is_symlink())

    def test_ensure_base_prefix_lifecycle(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td).resolve()
            prefixes = root / "prefixs"
            wine = self._make_fake_wine_root(root, version="1.0")
            fake_run, wineboot_calls, reg_add_calls, wineserver_calls = self._make_fake_wine_runner()

            with mock.patch.object(bp, "PREFIXES_ROOT", prefixes), \
                 mock.patch.object(bp.subprocess, "run", side_effect=fake_run):
                first = bp.ensure_base_prefix(wine)
                self.assertTrue(first.created)
                self.assertEqual(len(wineboot_calls), 1)
                self.assertEqual(len(reg_add_calls), 1)
                self.assertGreaterEqual(len(wineserver_calls), 1)
                self.assertTrue((first.prefix_path / bp.BASE_PREFIX_MARKER).is_file())
                self.assertEqual(sp.read_retina_mode(first.prefix_path / "user.reg"), "N")
                self.assertFalse(
                    (first.prefix_path / "drive_c/windows/syswow64/winemetal_dxmt9.dll").exists()
                )
                self.assertFalse(
                    (first.prefix_path / "drive_c/windows/syswow64/winedxca.dll").exists()
                )
                self.assertEqual(
                    sp.audit_prefix(first.prefix_path, wine=wine, check_dxmt9=True),
                    [],
                )

                second = bp.ensure_base_prefix(wine)
                self.assertFalse(second.created)
                self.assertEqual(len(wineboot_calls), 1)

                upgraded = replace(wine, version="1.1")
                third = bp.ensure_base_prefix(upgraded)
                self.assertTrue(third.created)
                self.assertEqual(len(wineboot_calls), 2)

                fourth = bp.ensure_base_prefix(upgraded, rebuild=True)
                self.assertTrue(fourth.created)
                self.assertEqual(len(wineboot_calls), 3)

            # Failure during wineboot leaves no _base and no .tmp.* directory.
            fail_prefixes = root / "fail-prefixs"
            fail_run, _, _, _ = self._make_fake_wine_runner(fail_wineboot=True)
            with mock.patch.object(bp, "PREFIXES_ROOT", fail_prefixes), \
                 mock.patch.object(bp.subprocess, "run", side_effect=fail_run):
                with self.assertRaises(RuntimeError):
                    bp.ensure_base_prefix(wine)
            wine_dir = fail_prefixes / wine.id
            self.assertFalse((wine_dir / "_base").exists())
            self.assertEqual(list(wine_dir.glob("*.tmp.*")), [])

    @unittest.skipUnless(sys.platform == "darwin", "requires macOS APFS")
    def test_bootstrap_cow_default_reuse_rebuild_retina_and_opt_out(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td).resolve()
            if not bp.is_apfs_path(root):
                self.skipTest("temporary directory is not on APFS")
            prefixes = root / "prefixs"
            apps = root / "apps_3rd"
            wine = self._make_fake_wine_root(root)
            fake_run, wineboot_calls, reg_add_calls, _ = self._make_fake_wine_runner()

            with mock.patch.object(bp, "PREFIXES_ROOT", prefixes), \
                 mock.patch.object(bp, "APPS_3RD_ROOT", apps), \
                 mock.patch.object(bp.subprocess, "run", side_effect=fake_run):
                # 1) First app creates _base once and clones via APFS CoW.
                r1 = bp.bootstrap(name="app-one", wine=wine)
                self.assertEqual(r1.method, "apfs-cow")
                self.assertTrue(r1.base_created)
                self.assertEqual(r1.cloned_from, bp.base_prefix_for(wine))
                self.assertFalse(bp.is_base_prefix(r1.prefix_path))
                self.assertEqual(len(wineboot_calls), 1)
                self.assertEqual(len(reg_add_calls), 1)  # _base only; clone already RetinaMode=N
                self.assertTrue((r1.prefix_path / "dosdevices/d:").is_symlink())
                self.assertEqual(
                    (r1.prefix_path / "dosdevices/d:").resolve(),
                    (apps / "app-one").resolve(),
                )

                # 2) Second app reuses _base with zero wineboot calls.
                r2 = bp.bootstrap(name="app-two", wine=wine)
                self.assertEqual(r2.method, "apfs-cow")
                self.assertFalse(r2.base_created)
                self.assertEqual(len(wineboot_calls), 1)
                self.assertEqual(len(reg_add_calls), 1)

                # 3) Existing initialized prefix is preserved when rebuild=False.
                sentinel = r2.prefix_path / "sentinel.txt"
                sentinel.write_text("keep", encoding="utf-8")
                r2_existing = bp.bootstrap(name="app-two", wine=wine)
                self.assertEqual(r2_existing.method, "existing")
                self.assertIsNone(r2_existing.cloned_from)
                self.assertTrue(sentinel.is_file())

                # 4) rebuild=True replaces app prefix cleanly from _base.
                r2_rebuilt = bp.bootstrap(name="app-two", wine=wine, rebuild=True)
                self.assertEqual(r2_rebuilt.method, "apfs-cow")
                self.assertFalse(sentinel.exists())
                self.assertEqual(len(wineboot_calls), 1)

                # 5) retina_mode=True mutates only the cloned app prefix.
                r3 = bp.bootstrap(name="app-retina", wine=wine, retina_mode=True)
                self.assertEqual(sp.read_retina_mode(r3.prefix_path / "user.reg"), "Y")
                self.assertEqual(sp.read_retina_mode(bp.base_prefix_for(wine) / "user.reg"), "N")

                # 6) Explicit opt-out (--no-cow) runs direct wineboot without touching _base.
                r4 = bp.bootstrap(name="app-direct", wine=wine, use_cow=False)
                self.assertEqual(r4.method, "wineboot")
                self.assertIsNone(r4.cloned_from)
                self.assertEqual(len(wineboot_calls), 2)

            # Non-APFS fallback runs direct wineboot without creating _base.
            non_apfs_prefixes = root / "non-apfs-prefixs"
            non_apfs_run, nb_calls, _, _ = self._make_fake_wine_runner()
            with mock.patch.object(bp, "PREFIXES_ROOT", non_apfs_prefixes), \
                 mock.patch.object(bp, "APPS_3RD_ROOT", apps), \
                 mock.patch.object(bp, "is_apfs_path", return_value=False), \
                 mock.patch.object(bp.subprocess, "run", side_effect=non_apfs_run):
                r_fb = bp.bootstrap(name="app-fb", wine=wine, use_cow=True)
                self.assertEqual(r_fb.method, "wineboot")
                self.assertIsNone(r_fb.cloned_from)
                self.assertEqual(len(nb_calls), 1)
                self.assertFalse((non_apfs_prefixes / wine.id / "_base").exists())

    def test_init_base_dry_run_and_live(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td).resolve()
            prefixes = root / "prefixs"
            wine = self._make_fake_wine_root(root)
            fake_run, _, _, _ = self._make_fake_wine_runner()

            buf = StringIO()
            with mock.patch.object(sp, "_resolve_wine", return_value=wine), \
                 mock.patch.object(bp, "PREFIXES_ROOT", prefixes), \
                 mock.patch("sys.stdout", buf):
                rc = sp.main(["init-base", "--dry-run", "--json"])
            self.assertEqual(rc, 0)
            plan = json.loads(buf.getvalue())
            self.assertEqual(plan["base_prefix"], str(prefixes / wine.id / "_base"))
            self.assertFalse(plan["exists"])

            buf_live = StringIO()
            with mock.patch.object(sp, "_resolve_wine", return_value=wine), \
                 mock.patch.object(bp, "PREFIXES_ROOT", prefixes), \
                 mock.patch.object(bp.subprocess, "run", side_effect=fake_run), \
                 mock.patch("sys.stdout", buf_live):
                rc_live = sp.main(["init-base", "--json"])
            self.assertEqual(rc_live, 0)
            live = json.loads(buf_live.getvalue())
            self.assertTrue(live["created"])
            self.assertEqual(live["audit_issues"], [])

    def test_create_cow_flags_and_clone_game(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td).resolve()
            wine_root = root / "wine"
            wine_root.mkdir()
            wine = self._make_wine(wine_root, wid="hadron-0.4.1", arch="arm64")

            # Default dry-run enables CoW; --no-cow disables it.
            buf = StringIO()
            with mock.patch.object(sp, "_resolve_wine", return_value=wine), \
                 mock.patch("sys.stdout", buf):
                rc = sp.main(["create", "--name", "app-d3d9-cow", "--dry-run", "--json"])
            self.assertEqual(rc, 0)
            payload = json.loads(buf.getvalue())
            self.assertTrue(payload["use_cow"])
            self.assertEqual(payload["base_prefix"], str(bp.base_prefix_for(wine)))
            self.assertFalse(payload["clone_game"])

            buf_nocow = StringIO()
            with mock.patch.object(sp, "_resolve_wine", return_value=wine), \
                 mock.patch("sys.stdout", buf_nocow):
                rc_nc = sp.main(["create", "--name", "app-d3d9-cow", "--no-cow", "--dry-run", "--json"])
            self.assertEqual(rc_nc, 0)
            self.assertFalse(json.loads(buf_nocow.getvalue())["use_cow"])

            # --clone-game without --game-dir must exit 2.
            with mock.patch.object(sp, "_resolve_wine", return_value=wine), \
                 mock.patch("sys.stderr", StringIO()):
                rc_missing = sp.main(["create", "--name", "app-d3d9-cow", "--clone-game"])
            self.assertEqual(rc_missing, 2)

            if sys.platform == "darwin" and bp.is_apfs_path(root):
                game_src = root / "game-src"
                game_src.mkdir()
                (game_src / "cfg.ini").write_text("base", encoding="utf-8")
                prefixes = root / "prefixs"
                apps = root / "apps_3rd"

                def fake_bootstrap(**kwargs):
                    pfx = prefixes / wine.id / kwargs["name"]
                    (pfx / "drive_c").mkdir(parents=True, exist_ok=True)
                    (pfx / "dosdevices").mkdir(parents=True, exist_ok=True)
                    (pfx / "user.reg").write_text(
                        '[Software\\\\Wine\\\\Mac Driver]\n"RetinaMode"="N"\n',
                        encoding="utf-8",
                    )
                    return bp.BootstrapResult(
                        prefix_path=pfx,
                        wine=wine,
                        drive_letter=kwargs["drive_letter"],
                        mmap_errors=0,
                        degraded=False,
                        method="apfs-cow",
                        cloned_from=prefixes / wine.id / "_base",
                        base_created=False,
                    )

                buf_clone = StringIO()
                with mock.patch.object(sp, "_resolve_wine", return_value=wine), \
                     mock.patch.object(sp, "APPS_3RD_ROOT", apps), \
                     mock.patch.object(sp, "prefix_for", side_effect=lambda n, w: prefixes / w.id / n), \
                     mock.patch.object(sp, "bootstrap", side_effect=fake_bootstrap), \
                     mock.patch("sys.stdout", buf_clone):
                    rc_clone = sp.main([
                        "create",
                        "--name", "app-d3d9-clone",
                        "--game-dir", str(game_src),
                        "--subdir-link", "Games/CloneDemo",
                        "--clone-game",
                        "--no-stage-dxmt9",
                        "--json",
                    ])
                self.assertEqual(rc_clone, 0)
                clone_out = json.loads(buf_clone.getvalue())
                self.assertEqual(clone_out["bootstrap_method"], "apfs-cow")
                cloned_cfg = prefixes / wine.id / "app-d3d9-clone/drive_c/Games/CloneDemo/cfg.ini"
                self.assertTrue(cloned_cfg.is_file())
                self.assertTrue((apps / "app-d3d9-clone").is_symlink())
                cloned_cfg.write_text("isolated", encoding="utf-8")
                self.assertEqual((game_src / "cfg.ini").read_text(encoding="utf-8"), "base")

                # Non-empty clone destination fails without --rebuild, succeeds with --rebuild.
                with mock.patch.object(sp, "_resolve_wine", return_value=wine), \
                     mock.patch.object(sp, "APPS_3RD_ROOT", apps), \
                     mock.patch.object(sp, "prefix_for", side_effect=lambda n, w: prefixes / w.id / n), \
                     mock.patch.object(sp, "bootstrap", side_effect=fake_bootstrap), \
                     mock.patch("sys.stderr", StringIO()):
                    rc_refuse = sp.main([
                        "create",
                        "--name", "app-d3d9-clone",
                        "--game-dir", str(game_src),
                        "--subdir-link", "Games/CloneDemo",
                        "--clone-game",
                        "--no-stage-dxmt9",
                    ])
                self.assertEqual(rc_refuse, 1)

                with mock.patch.object(sp, "_resolve_wine", return_value=wine), \
                     mock.patch.object(sp, "APPS_3RD_ROOT", apps), \
                     mock.patch.object(sp, "prefix_for", side_effect=lambda n, w: prefixes / w.id / n), \
                     mock.patch.object(sp, "bootstrap", side_effect=fake_bootstrap), \
                     mock.patch("sys.stdout", StringIO()):
                    rc_rebuild = sp.main([
                        "create",
                        "--name", "app-d3d9-clone",
                        "--game-dir", str(game_src),
                        "--subdir-link", "Games/CloneDemo",
                        "--clone-game",
                        "--rebuild",
                        "--no-stage-dxmt9",
                    ])
                self.assertEqual(rc_rebuild, 0)
                self.assertEqual(cloned_cfg.read_text(encoding="utf-8"), "base")

    def test_audit_base_prefix_clean_and_polluted(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td).resolve()
            wine = self._make_wine(root / "wine", wid="hadron-0.4.1", arch="arm64")
            base = root / "_base"
            (base / "drive_c/windows/syswow64").mkdir(parents=True)
            (base / "user.reg").write_text(
                '[Software\\\\Wine\\\\Mac Driver]\n"RetinaMode"="N"\n',
                encoding="utf-8",
            )
            (base / bp.BASE_PREFIX_MARKER).write_text(
                json.dumps({"wine_id": "hadron-0.4.1", "host_arch": "arm64"}),
                encoding="utf-8",
            )
            self.assertEqual(sp.audit_prefix(base, wine=wine, check_dxmt9=True), [])

            (base / "drive_c/windows/syswow64/winemetal_dxmt9.dll").write_bytes(b"dll")
            (base / "drive_c/windows/syswow64/winedxca.dll").write_bytes(b"dxca")
            (base / bp.BASE_PREFIX_MARKER).write_text(
                json.dumps({"wine_id": "other-wine", "host_arch": "x86_64"}),
                encoding="utf-8",
            )
            joined = "\n".join(sp.audit_prefix(base, wine=wine, check_dxmt9=True))
            self.assertIn("marker mismatch", joined)
            self.assertIn("winemetal_dxmt9.dll", joined)
            self.assertIn("winedxca.dll", joined)


if __name__ == "__main__":
    unittest.main()
