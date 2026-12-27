"""Tests for scripts/wine/resolve.py.

Run:
    python3 -m unittest tests.scripts.test_wine_resolve

Or via meson once the test() entry is registered:
    meson test -C build wine_resolve
"""

import os
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT))

from scripts.wine import resolve  # noqa: E402
from scripts.run_apps import run_experiment  # noqa: E402

FIXTURE_DIR = REPO_ROOT / "tests" / "scripts" / "fixtures"


class LoadManifestTests(unittest.TestCase):
    def test_good_manifest_loads_two_entries(self):
        entries = resolve.load_manifest(FIXTURE_DIR / "wine_manifest_good.toml")
        self.assertEqual(len(entries), 2)
        ids = sorted(e.id for e in entries)
        self.assertEqual(ids, ["fake-dxmt", "fake-vanilla"])

    def test_path_expands_repo_root(self):
        entries = resolve.load_manifest(FIXTURE_DIR / "wine_manifest_good.toml")
        vanilla = next(e for e in entries if e.id == "fake-vanilla")
        self.assertTrue(vanilla.path.is_absolute())
        self.assertTrue(str(vanilla.path).startswith(str(REPO_ROOT)))
        self.assertTrue((vanilla.path / "bin" / "wine").exists())

    def test_optional_fields_default_to_none(self):
        entries = resolve.load_manifest(FIXTURE_DIR / "wine_manifest_good.toml")
        vanilla = next(e for e in entries if e.id == "fake-vanilla")
        dxmt = next(e for e in entries if e.id == "fake-dxmt")
        self.assertIsNone(vanilla.notes)
        self.assertEqual(dxmt.notes, "second entry, exercises optional fields")
        self.assertEqual(vanilla.metal_surface_protocol, "unsupported")
        self.assertEqual(
            dxmt.metal_surface_protocol,
            "legacy-macdrv-symbols:fake-dxmt",
        )

    def test_invalid_surface_protocol_raises(self):
        fixture = FIXTURE_DIR / "wine_manifest_invalid_protocol.toml"
        with self.assertRaises(resolve.ManifestError) as cm:
            resolve.load_manifest(fixture)
        self.assertIn("metal_surface_protocol", str(cm.exception))

    def test_unqualified_legacy_surface_protocol_raises(self):
        fixture = FIXTURE_DIR / "wine_manifest_unqualified_legacy.toml"
        with self.assertRaises(resolve.ManifestError) as cm:
            resolve.load_manifest(fixture)
        self.assertIn("legacy-macdrv-symbols:legacy-runtime", str(cm.exception))

    def test_mismatched_legacy_identity_raises(self):
        fixture = FIXTURE_DIR / "wine_manifest_mismatched_legacy.toml"
        with self.assertRaises(resolve.ManifestError) as cm:
            resolve.load_manifest(fixture)
        self.assertIn("legacy-macdrv-symbols:legacy-runtime", str(cm.exception))

    def test_duplicate_id_raises(self):
        with self.assertRaises(resolve.ManifestError) as cm:
            resolve.load_manifest(FIXTURE_DIR / "wine_manifest_dup_id.toml")
        self.assertIn("duplicate id", str(cm.exception).lower())

    def test_missing_required_field_raises(self):
        with self.assertRaises(resolve.ManifestError) as cm:
            resolve.load_manifest(FIXTURE_DIR / "wine_manifest_missing_field.toml")
        self.assertIn("variant", str(cm.exception).lower())


class ResolveWineIdTests(unittest.TestCase):
    def setUp(self):
        self.entries = resolve.load_manifest(FIXTURE_DIR / "wine_manifest_good.toml")

    def test_cli_takes_priority_over_env_and_catalogue(self):
        entry, source = resolve.resolve_wine_id(
            entries=self.entries,
            cli_arg="fake-vanilla",
            env_var="fake-dxmt",
            catalogue_value="fake-dxmt",
            app_name="x",
        )
        self.assertEqual(entry.id, "fake-vanilla")
        self.assertEqual(source, "--wine-id")

    def test_env_takes_priority_over_catalogue(self):
        entry, source = resolve.resolve_wine_id(
            entries=self.entries,
            cli_arg=None,
            env_var="fake-vanilla",
            catalogue_value="fake-dxmt",
            app_name="x",
        )
        self.assertEqual(entry.id, "fake-vanilla")
        self.assertEqual(source, "DXMT9_EXPERIMENT_WINE_ID")

    def test_catalogue_used_when_no_cli_or_env(self):
        entry, source = resolve.resolve_wine_id(
            entries=self.entries,
            cli_arg=None,
            env_var=None,
            catalogue_value="fake-vanilla",
            app_name="x",
        )
        self.assertEqual(entry.id, "fake-vanilla")
        self.assertIn("CATALOGUE", source)

    def test_unknown_id_raises_with_diagnostic(self):
        with self.assertRaises(resolve.ManifestError) as cm:
            resolve.resolve_wine_id(
                entries=self.entries,
                cli_arg="nonexistent",
                env_var=None,
                catalogue_value=None,
                app_name="x",
            )
        msg = str(cm.exception)
        self.assertIn("nonexistent", msg)
        self.assertIn("manifest.toml", msg)

    def test_no_id_anywhere_raises(self):
        with self.assertRaises(resolve.ManifestError) as cm:
            resolve.resolve_wine_id(
                entries=self.entries,
                cli_arg=None,
                env_var=None,
                catalogue_value=None,
                app_name="some-app",
            )
        self.assertIn("some-app", str(cm.exception))

    def test_spawn_gate_accepts_identity_qualified_legacy(self):
        entry = next(e for e in self.entries if e.id == "fake-dxmt")
        resolve.validate_wsi_spawn(entry)

    def test_owned_layer_manifest_and_spawn_gate(self):
        with tempfile.TemporaryDirectory() as tmp:
            manifest = Path(tmp) / "manifest.toml"
            manifest.write_text(
                '[[wine]]\n'
                'id = "stock-winehq"\n'
                'source = "winehq"\n'
                'variant = "staging"\n'
                'path = "/tmp/nonexistent-winehq"\n'
                'metal_surface_protocol = "winehq-owned-layer:stock-winehq"\n',
                encoding="utf-8",
            )
            entries = resolve.load_manifest(manifest)
            self.assertEqual(len(entries), 1)
            resolve.validate_wsi_spawn(entries[0])

            for bad in ("winehq-owned-layer", "winehq-owned-layer:other"):
                manifest.write_text(
                    '[[wine]]\n'
                    'id = "stock-winehq"\n'
                    'source = "winehq"\n'
                    'variant = "staging"\n'
                    'path = "/tmp/nonexistent-winehq"\n'
                    f'metal_surface_protocol = "{bad}"\n',
                    encoding="utf-8",
                )
                with self.assertRaises(resolve.ManifestError):
                    resolve.load_manifest(manifest)

    def test_spawn_gate_rejects_unsupported_without_opt_in(self):
        entry = next(e for e in self.entries if e.id == "fake-vanilla")
        with self.assertRaises(resolve.ManifestError) as cm:
            resolve.validate_wsi_spawn(entry)
        self.assertIn("not spawnable", str(cm.exception))

    def test_spawn_gate_allows_unsupported_only_for_negative_test(self):
        entry = next(e for e in self.entries if e.id == "fake-vanilla")
        resolve.validate_wsi_spawn(
            entry, allow_unsupported_negative_test=True
        )


class RunnerPreSpawnGateTests(unittest.TestCase):
    def make_app(self) -> run_experiment.ExperimentApp:
        return run_experiment.ExperimentApp(
            name="wsi-gate-fixture",
            source="fixture",
            license="lgpl-2.1-or-later",
            source_kind="project-authored",
            license_scope="project-lgpl",
            binary="meson.build",
            launcher="meson.build",
            reference="meson.build",
            features=[],
            status="untested",
            wine_id=None,
        )

    def make_args(self) -> SimpleNamespace:
        return SimpleNamespace(
            binary=None,
            output_suffix=None,
            wine_id=None,
            wine_manifest=FIXTURE_DIR / "wine_manifest_good.toml",
            allow_unsupported_wsi_negative_test=False,
        )

    def assert_env_selection_never_spawns(self, wine_id: str) -> int:
        with tempfile.TemporaryDirectory() as temp_dir, mock.patch.dict(
            os.environ,
            {"DXMT9_EXPERIMENT_WINE_ID": wine_id},
            clear=False,
        ), mock.patch.object(
            run_experiment, "DEFAULT_OUTPUT_ROOT", Path(temp_dir)
        ), mock.patch.object(
            run_experiment.subprocess, "Popen"
        ) as popen:
            result = run_experiment.run_experiment(
                self.make_app(), self.make_args()
            )
            popen.assert_not_called()
            return result

    def test_env_only_unsupported_entry_is_gated_before_spawn(self):
        self.assertEqual(
            self.assert_env_selection_never_spawns("fake-vanilla"), 2
        )

    def test_env_only_unknown_entry_is_gated_before_spawn(self):
        self.assertEqual(
            self.assert_env_selection_never_spawns("not-in-manifest"), 2
        )


if __name__ == "__main__":
    unittest.main()
