"""Unit tests for the pinned Hadron runtime installer."""

from __future__ import annotations

import hashlib
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT))

from scripts.wine import install_wine  # noqa: E402


class HadronInstallerTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.wine_dir = self.root / "experiments" / "wine"
        self.install_dir = self.wine_dir / install_wine.HADRON_ENGINE_ID
        self.archive = self.root / "Hadron-0.4.1.dmg"
        self.archive.write_bytes(b"fixture dmg bytes")
        self.archive_hash = hashlib.sha256(self.archive.read_bytes()).hexdigest()
        self.winemac_bytes = b"arm64 winemac fixture"
        self.winemac_hash = hashlib.sha256(self.winemac_bytes).hexdigest()

    def tearDown(self):
        self.temp.cleanup()

    def _make_runtime(self, runtime: Path, *, build_id=None):
        dist = runtime / "dist"
        wine_app = dist / "lib" / "wine" / "aarch64-unix" / "wine.app"
        wine_app.mkdir(parents=True)
        (runtime / "BUILD-ID").write_text(
            build_id if build_id is not None else install_wine.HADRON_BUILD_ID
        )
        (dist / "bin").mkdir(parents=True)
        (dist / "bin" / "wine").symlink_to(
            "../lib/wine/aarch64-unix/wine.app/Contents/MacOS/wine"
        )
        (wine_app / "Contents" / "MacOS").mkdir(parents=True)
        (wine_app / "Contents" / "MacOS" / "wine").write_bytes(b"wine loader")
        (dist / "bin" / "wineserver").write_bytes(b"wineserver")
        winemac = dist / "lib" / "wine" / "aarch64-unix" / "winemac.so"
        winemac.write_bytes(self.winemac_bytes)
        return winemac

    def _patch_installer(self, run_side_effect):
        stack = mock.patch.multiple(
            install_wine,
            WINE_DIR=self.wine_dir,
            HADRON_INSTALL_DIR=self.install_dir,
            HADRON_DMG_SHA256=self.archive_hash,
            HADRON_WINEMAC_SHA256=self.winemac_hash,
        )
        stack.start()
        self.addCleanup(stack.stop)
        run_patch = mock.patch.object(install_wine.subprocess, "run", side_effect=run_side_effect)
        self.addCleanup(run_patch.stop)
        run_patch.start()
        symbol_patch = mock.patch.object(install_wine, "_has_symbol", return_value=True)
        self.addCleanup(symbol_patch.stop)
        symbol_patch.start()

    def test_install_copies_runtime_layout_and_detaches_read_only_image(self):
        app_holder = {}
        calls = []

        def run(args, **kwargs):
            calls.append((args, kwargs))
            if args[1] == "attach":
                mountpoint = Path(args[args.index("-mountpoint") + 1])
                app = mountpoint / "Hadron.app"
                runtime = app / "Contents" / "SharedSupport" / "runtime"
                self._make_runtime(runtime)
                app_holder["app"] = app
            return mock.Mock(returncode=0, stdout="", stderr="")

        self._patch_installer(run)
        with mock.patch.object(install_wine, "_verify_hadron_app_signature") as verify_sig:
            result = install_wine.install_hadron(archive=self.archive)

        self.assertEqual(result.dist_dir, self.install_dir / "dist")
        self.assertEqual(result.build_id, install_wine.HADRON_BUILD_ID)
        self.assertEqual(
            (result.dist_dir / "bin" / "wine").readlink().as_posix(),
            "../lib/wine/aarch64-unix/wine.app/Contents/MacOS/wine",
        )
        self.assertEqual(result.winemac_so.read_bytes(), self.winemac_bytes)
        verify_sig.assert_called_once_with(app_holder["app"])
        attach_args = calls[0][0]
        self.assertIn("-readonly", attach_args)
        self.assertIn("-mountpoint", attach_args)
        self.assertEqual(calls[-1][0][1], "detach")

    def test_repeat_install_replaces_with_same_complete_runtime(self):
        def run(args, **kwargs):
            if args[1] == "attach":
                mountpoint = Path(args[args.index("-mountpoint") + 1])
                self._make_runtime(
                    mountpoint
                    / "Hadron.app"
                    / "Contents"
                    / "SharedSupport"
                    / "runtime"
                )
            return mock.Mock(returncode=0, stdout="", stderr="")

        self._patch_installer(run)
        first = install_wine.install_hadron(archive=self.archive)
        first_layout = self._snapshot_layout(self.install_dir)
        second = install_wine.install_hadron(archive=self.archive)
        second_layout = self._snapshot_layout(self.install_dir)
        self.assertEqual(first.winemac_so.read_bytes(), second.winemac_so.read_bytes())
        self.assertEqual(first_layout, second_layout)
        self.assertTrue((self.install_dir / "dist" / "bin" / "wine").is_symlink())

    @staticmethod
    def _snapshot_layout(root: Path):
        result = {}
        for path in root.rglob("*"):
            relative = path.relative_to(root).as_posix()
            if path.is_symlink():
                result[relative] = ("symlink", path.readlink().as_posix())
            elif path.is_file():
                result[relative] = ("file", path.read_bytes())
            else:
                result[relative] = ("directory",)
        return result

    def test_bad_build_id_preserves_previous_install_and_detaches(self):
        self.install_dir.mkdir(parents=True)
        (self.install_dir / "sentinel").write_text("old install")
        calls = []

        def run(args, **kwargs):
            calls.append(args)
            if args[1] == "attach":
                mountpoint = Path(args[args.index("-mountpoint") + 1])
                self._make_runtime(
                    mountpoint
                    / "Hadron.app"
                    / "Contents"
                    / "SharedSupport"
                    / "runtime",
                    build_id="wrong-build",
                )
            return mock.Mock(returncode=0, stdout="", stderr="")

        self._patch_installer(run)
        with self.assertRaisesRegex(RuntimeError, "BUILD-ID"):
            install_wine.install_hadron(archive=self.archive)
        self.assertEqual((self.install_dir / "sentinel").read_text(), "old install")
        self.assertEqual(calls[-1][1], "detach")
        self.assertEqual(list(self.wine_dir.glob(".hadron-0.4.1.staged-*")), [])

    def test_invalid_archive_hash_is_rejected_before_mount(self):
        self.archive.write_bytes(b"altered")
        self._patch_installer(lambda *args, **kwargs: self.fail("must not mount"))
        with self.assertRaisesRegex(RuntimeError, "SHA-256 mismatch"):
            install_wine.install_hadron(archive=self.archive)

    def test_required_legacy_symbol_is_checked(self):
        runtime = self.root / "runtime"
        winemac = self._make_runtime(runtime)
        with (
            mock.patch.object(install_wine, "HADRON_WINEMAC_SHA256", self.winemac_hash),
            mock.patch.object(install_wine, "_sha256", return_value=self.winemac_hash),
            mock.patch.object(install_wine, "_has_symbol", return_value=False),
        ):
            with self.assertRaisesRegex(RuntimeError, "_macdrv_functions"):
                install_wine._validate_hadron_runtime(runtime)
        self.assertTrue(winemac.exists())

    def test_signature_check_uses_strict_deep_codesign_verification(self):
        app = self.root / "Hadron.app"
        with mock.patch.object(install_wine.subprocess, "run") as run:
            install_wine._verify_hadron_app_signature(app)
        run.assert_called_once_with(
            ["/usr/bin/codesign", "--verify", "--deep", "--strict", str(app)],
            check=True,
        )


if __name__ == "__main__":
    unittest.main()
