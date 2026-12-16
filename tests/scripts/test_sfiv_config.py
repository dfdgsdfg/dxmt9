"""Exercise the SFIV display settings without starting Wine."""

from pathlib import Path
import runpy
import sys
import tempfile
import tomllib
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from experiments.launchers.sfiv_config import config_path, display_config  # noqa: E402


class SfivConfigTests(unittest.TestCase):
    def test_catalogue_default_and_fresh_config(self):
        apps = tomllib.loads((ROOT / "experiments/CATALOGUE.toml").read_text())["app"]
        app = next(row for row in apps if row["name"] == "app-d3d9-sfiv-benchmark")
        self.assertEqual(app["launcher_env"], {"WINEMSYNC": "1", "WINEESYNC": "0"})
        self.assertEqual(display_config(b"", True),
                         b"[DISPLAY]\r\nResolution=1280x800\r\nVSync=OFF\r\n")

    def test_profile_comes_from_wine(self):
        with tempfile.TemporaryDirectory() as tmp:
            prefix = Path(tmp).resolve()
            for user in ("crossover", "Local User"):
                (prefix / "user.reg").write_text(
                    rf'"Local AppData"="C:\\users\\{user}\\AppData\\Local"' + "\n"
                )
                self.assertEqual(config_path(prefix), prefix / "drive_c/users" / user /
                                 "AppData/Local/CAPCOM/STREETFIGHTERIVBENCHMARK/config.ini")

    def test_fresh_prefix_and_redirected_profile(self):
        with tempfile.TemporaryDirectory() as tmp, patch("getpass.getuser", return_value="tester"):
            prefix = Path(tmp).resolve()
            profile = prefix / "drive_c/users/tester"
            self.assertEqual(config_path(prefix), profile /
                             "AppData/Local/CAPCOM/STREETFIGHTERIVBENCHMARK/config.ini")
            profile.mkdir(parents=True)
            (profile / "AppData").symlink_to(prefix)
            with self.assertRaises(ValueError):
                config_path(prefix)

    def test_fixed_resolution_preserves_unrelated_settings(self):
        initial = b"[DISPLAY]\r\nResolution=\r\nVSync=ON\r\n[GAME]\r\nResolution=keep\r\n"
        expected = initial.replace(b"Resolution=\r", b"Resolution=1280x800\r")
        self.assertEqual(display_config(initial, False), expected)
        self.assertEqual(display_config(expected, False), expected)
        self.assertEqual(display_config(initial, True),
                         expected.replace(b"VSync=ON", b"VSync=OFF"))

    def test_missing_fields(self):
        self.assertEqual(display_config(b"[DISPLAY]\n[GAME]\nFPS=ON", True),
                         b"[DISPLAY]\nResolution=1280x800\nVSync=OFF\n[GAME]\nFPS=ON")

    def test_launcher_writes_fixed_resolution_and_output_copy(self):
        with tempfile.TemporaryDirectory() as tmp:
            prefix = Path(tmp).resolve()
            config = config_path(prefix)
            config.parent.mkdir(parents=True)
            config.write_bytes(b"[DISPLAY]\nResolution=1280x720\nVSync=ON\n[GAME]\nFPS=ON\n")
            with patch.dict("os.environ", {
                "DXMT9_EXPERIMENT_PREFIX": str(prefix),
                "DXMT9_EXPERIMENT_OUTPUT_DIR": str(prefix),
                "DXMT9_DISABLE_VSYNC": "1",
                "DXMT9_SFIV_RESOLUTION": "1024x768",
            }):
                runpy.run_path(str(ROOT / "experiments/launchers/sfiv_config.py"), run_name="__main__")
            expected = b"[DISPLAY]\nResolution=1280x800\nVSync=OFF\n[GAME]\nFPS=ON\n"
            self.assertEqual(config.read_bytes(), expected)
            self.assertEqual((prefix / "sfiv-requested.ini").read_bytes(), expected)


if __name__ == "__main__":
    unittest.main()
