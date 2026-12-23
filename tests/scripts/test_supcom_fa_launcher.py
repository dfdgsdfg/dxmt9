"""Exercise Forged Alliance splash selection without Wine or game assets."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from scripts.run_apps.run_experiment import load_catalogue  # noqa: E402


class SupComLauncherTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.launcher = self.root / "app-d3d9-supcom-fa.sh"
        self.launcher.write_bytes((ROOT / "experiments/launchers" / self.launcher.name).read_bytes())
        (self.root / "common.sh").write_text(
            'exp_repo_root="$DXMT9_EXPERIMENT_PREFIX"\n'
            'exp_stage_dxmt9() { :; }\n'
            'exp_stage_dxca() { :; }\n'
            'exp_run_wine_binary() { printf "arg=%s\\n" "$@"; }\n'
        )
        self.prefs = (self.root / "drive_c/users/test/AppData/Local/Gas Powered Games"
                      / "Supreme Commander Forged Alliance")
        self.prefs.mkdir(parents=True)
        self.original = self.prefs / "Game.prefs"
        self.profile = self.prefs / "dxmt9-skip-intro.prefs"

    def launch(self, **options):
        env = {k: v for k, v in os.environ.items() if not k.startswith("DXMT9_")}
        env.update(USER="test", DXMT9_EXPERIMENT_PREFIX=str(self.root),
                   DXMT9_EXPERIMENT_BINARY="test.exe", **options)
        result = subprocess.run(["/bin/bash", str(self.launcher)], env=env, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        return [line[4:] for line in result.stdout.splitlines() if line.startswith("arg=")]

    def test_skip_only_splash_and_preserve_both_profiles(self):
        original = b"movie = { volume = 8 }\r\n"
        self.original.write_bytes(original)
        args = ["test.exe", "/prefs", self.profile.name]
        self.assertEqual(self.launch(), args)
        seed = self.profile.read_bytes()
        self.assertTrue(seed.startswith(original))
        self.assertIn(b"movie.nologo = true", seed)
        saved = seed + b"saved = true\r\n"
        self.profile.write_bytes(saved)
        self.assertEqual(self.launch(), args)
        self.assertEqual(self.profile.read_bytes(), saved)
        self.assertEqual(self.original.read_bytes(), original)

    def test_fresh_prefix(self):
        self.assertEqual(self.launch(), ["test.exe", "/prefs", self.profile.name])
        self.assertIn("movie.nologo = true", self.profile.read_text())
        self.assertFalse(self.original.exists())

    def test_opt_out_and_explicit_profile(self):
        self.assertEqual(self.launch(DXMT9_SUPCOM_FA_NOMOVIE="0"), ["test.exe"])
        self.assertEqual(self.launch(DXMT9_SUPCOM_FA_EXTRA=r"/log C:\app.log /Prefs custom.prefs",
                                     DXMT9_SUPCOM_FA_NOSOUND="1"),
                         ["test.exe", "/nosound", "/log", r"C:\app.log", "/Prefs", "custom.prefs"])
        self.assertFalse(self.profile.exists())

    def test_capture_uses_game_window_title(self):
        apps = load_catalogue(ROOT / "experiments/CATALOGUE.toml")
        game = next(app for app in apps if app.name == "app-d3d9-supcom-fa")
        self.assertEqual(game.window_title, "Forged Alliance")
        self.assertTrue(game.capture_offscreen_window)
        triangle = next(app for app in apps if app.name == "conf-d3d9-triangle")
        self.assertFalse(triangle.capture_offscreen_window)


if __name__ == "__main__":
    unittest.main()
