"""Exercise the SFIV display settings without starting Wine."""

import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import tomllib
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from scripts.run_apps.sfiv_config import config_path, display_config  # noqa: E402


class SfivConfigTests(unittest.TestCase):
    def test_launch_arguments_and_invalid_mode(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            launcher = work / "launchers"
            launcher.mkdir()
            (launcher / "app-d3d9-sfiv-benchmark.sh").write_bytes(
                (ROOT / "experiments/launchers/app-d3d9-sfiv-benchmark.sh").read_bytes()
            )
            run_apps = work / "scripts/run_apps"
            run_apps.mkdir(parents=True)
            (run_apps / "sfiv_config.py").write_bytes(
                (ROOT / "scripts/run_apps/sfiv_config.py").read_bytes()
            )
            scripts = work / "scripts"
            scripts.mkdir(exist_ok=True)
            wrapper = scripts / "run_python.sh"
            wrapper.write_text('#!/bin/bash\nexec "$TEST_PYTHON" "$@"\n')
            wrapper.chmod(0o700)
            helper = work / "experiments/apps/tool-winctl/tool-winctl-x64.exe"
            helper.parent.mkdir(parents=True)
            helper.touch()
            wine = work / "wine"
            wine.write_text('#!/bin/bash\necho "$WINEPREFIX $*"\n')
            wine.chmod(0o700)
            (launcher / "common.sh").write_text(
                'exp_stage_dxmt9() { echo staged; }\n'
                'exp_run_wine_binary() { printf "arg=%s\\n" "$@"; wait; }\n'
                'sleep() { :; }\n'
                f'exp_winctl_binary() {{ printf "%s\\n" {str(helper)!r}; }}\n'
                'exp_repo_root="$DXMT9_EXPERIMENT_OUTPUT_DIR"\n'
            )
            env = {k: v for k, v in os.environ.items() if not k.startswith("DXMT9_")}
            env.update(TEST_PYTHON=sys.executable, DXMT9_EXPERIMENT_PREFIX=tmp, DXMT9_EXPERIMENT_OUTPUT_DIR=tmp,
                       DXMT9_EXPERIMENT_BINARY="test game.exe", DXMT9_EXPERIMENT_WINE_BIN=str(wine))
            for mode, expected in ((None, []), ("direct", ["-benchmark"]), ("menu", []),
                                   ("auto", []), ("invalid", None)):
                if mode:
                    env["DXMT9_SFIV_LAUNCH"] = mode
                result = subprocess.run(["bash", str(launcher / "app-d3d9-sfiv-benchmark.sh")],
                                        capture_output=True, text=True, env=env)
                if expected is None:
                    self.assertEqual(result.returncode, 2)
                    self.assertNotIn("staged", result.stdout)
                else:
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertIn(f"[sfiv] launch={mode or 'auto'}", result.stdout)
                    self.assertIn("[sfiv] args=-nojit" + (" -benchmark" if mode == "direct" else ""), result.stdout)
                    args = [line[4:] for line in result.stdout.splitlines() if line.startswith("arg=")]
                    self.assertEqual(args, ["test game.exe", "-nojit", *expected])
                    if mode in (None, "auto"):
                        self.assertIn(f"{tmp} {helper} wait --window STREET FIGHTER IV Benchmark", result.stdout)
                        self.assertEqual(result.stdout.count("enter --window STREET FIGHTER IV Benchmark "
                                                             "--exe StreetFighterIV_Benchmark.exe"), 1)
                        self.assertIn("[sfiv] menu-enter=sent", result.stdout)
                    else:
                        self.assertNotIn("menu-enter", result.stdout)

            env["DXMT9_SFIV_LAUNCH"] = "auto"
            source = helper.with_name("tool_winctl.cpp")
            source.touch()
            os.utime(helper, (1, 1))
            for state in ("stale", "missing"):
                with self.subTest(helper=state):
                    if state == "missing":
                        helper.unlink()
                    result = subprocess.run(["bash", str(launcher / "app-d3d9-sfiv-benchmark.sh")],
                                            capture_output=True, text=True, env=env)
                    self.assertEqual(result.returncode, 2)
                    self.assertIn("build_tool-winctl.sh", result.stderr)
                    self.assertNotIn("staged", result.stdout)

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
                runpy.run_path(str(ROOT / "scripts/run_apps/sfiv_config.py"), run_name="__main__")
            expected = b"[DISPLAY]\nResolution=1280x800\nVSync=OFF\n[GAME]\nFPS=ON\n"
            self.assertEqual(config.read_bytes(), expected)
            self.assertEqual((prefix / "sfiv-requested.ini").read_bytes(), expected)


if __name__ == "__main__":
    unittest.main()
