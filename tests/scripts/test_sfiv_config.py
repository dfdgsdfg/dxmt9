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

from scripts.run_apps import run_experiment  # noqa: E402
from scripts.run_apps.sfiv_config import config_path, display_config  # noqa: E402


SAMPLE_SFIV_RESULT = (
    "SCORE: 26793\r\n"
    "AVERAGE: 265.16FPS\r\n"
    "OS: Windows XP Professional\r\n"
    "CPU: Apple Silicon\r\n"
    "Memory: 4095MB\r\n"
    "Graphics Card: NVIDIA GeForce GTX 480\r\n"
    "Display Setting: 1280x800 60Hz \r\n"
    "\r\n"
    "(c)CAPCOM U.S.A., INC. 2008, 2009 ALL RIGHTS RESERVED.\r\n"
)


def _sfiv_result_log() -> str:
    lines = [
        "[dxmt9-perf] present_encoded=12000 draw_calls=2160000",
        "[dxmt9-perf] present_encoded=25000 draw_calls=4500000",
        "[dxmt9-perf] present_encoded=25060 draw_calls=4501980",
        "[dxmt9-perf] present_encoded=25120 draw_calls=4503960",
        "[dxmt9-perf] present_encoded=25180 draw_calls=4505940",
        "[dxmt9-perf] present_encoded=25240 draw_calls=4507920",
    ]
    return "\n".join(lines) + "\n"


def _make_mock_launcher_env(work: Path, wine_script: str) -> dict[str, str]:
    launcher = work / "launchers"
    launcher.mkdir(parents=True, exist_ok=True)
    (launcher / "app-d3d9-sfiv-benchmark.sh").write_bytes(
        (ROOT / "experiments/launchers/app-d3d9-sfiv-benchmark.sh").read_bytes()
    )
    run_apps = work / "scripts/run_apps"
    run_apps.mkdir(parents=True, exist_ok=True)
    (run_apps / "sfiv_config.py").write_bytes(
        (ROOT / "scripts/run_apps/sfiv_config.py").read_bytes()
    )
    wrapper = work / "scripts/run_python.sh"
    wrapper.write_text('#!/bin/bash\nexec "$TEST_PYTHON" "$@"\n')
    wrapper.chmod(0o700)
    helper = work / "tools/winctl/tool-winctl-x64.exe"
    helper.parent.mkdir(parents=True, exist_ok=True)
    helper.touch()
    wine = work / "wine"
    wine.write_text(wine_script)
    wine.chmod(0o700)
    (work / "drive_c").mkdir(parents=True, exist_ok=True)
    (launcher / "common.sh").write_text(
        'exp_stage_dxmt9() { echo staged; }\n'
        'exp_run_wine_binary() { printf "arg=%s\\n" "$@"; wait; }\n'
        'sleep() { :; }\n'
        f'exp_winctl_binary() {{ printf "%s\\n" {str(helper)!r}; }}\n'
        'exp_repo_root="$DXMT9_EXPERIMENT_OUTPUT_DIR"\n'
    )
    env = {k: v for k, v in os.environ.items() if not k.startswith("DXMT9_")}
    env.update(
        TEST_PYTHON=sys.executable,
        DXMT9_EXPERIMENT_PREFIX=str(work),
        DXMT9_EXPERIMENT_OUTPUT_DIR=str(work),
        DXMT9_EXPERIMENT_BINARY="test game.exe",
        DXMT9_EXPERIMENT_WINE_BIN=str(wine),
    )
    return env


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
            helper = work / "tools/winctl/tool-winctl-x64.exe"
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

    def test_auto_save_result_happy_path_and_close_option(self):
        mock_wine = (
            '#!/bin/bash\n'
            'printf "%s %s\\n" "$WINEPREFIX" "$*" >> "$WINEPREFIX/wine.calls"\n'
            'echo "$WINEPREFIX $*"\n'
            'shift\n'
            'cmd="$1"\n'
            'case "$cmd" in\n'
            '  dump)\n'
            '    if [[ "$*" == *"Save As"* ]]; then\n'
            '      if [[ -f "$WINEPREFIX/dialog_open" ]]; then\n'
            '        echo \'hwnd=0x00000001 class="Edit" id=1148 pid=1 visible=1 enabled=1 rect=0,0,10,10 text=""\'\n'
            '        exit 0\n'
            '      fi\n'
            '      exit 1\n'
            '    fi\n'
            '    ;;\n'
            '  sendkey)\n'
            '    touch "$WINEPREFIX/dialog_open"\n'
            '    exit 0\n'
            '    ;;\n'
            '  settext)\n'
            '    prev=""\n'
            '    for tok in "$@"; do\n'
            '      if [[ "$prev" == "--text" ]]; then\n'
            '        printf "%s" "${tok#C:\\\\}" > "$WINEPREFIX/save_name"\n'
            '      fi\n'
            '      prev="$tok"\n'
            '    done\n'
            '    exit 0\n'
            '    ;;\n'
            '  command)\n'
            '    name=$(cat "$WINEPREFIX/save_name")\n'
            '    printf "%s" "$MOCK_RESULT_TEXT" > "$WINEPREFIX/drive_c/$name"\n'
            '    exit 0\n'
            '    ;;\n'
            'esac\n'
            'exit 0\n'
        )
        for close_after_save in ("0", "1"):
            with self.subTest(close_after_save=close_after_save), tempfile.TemporaryDirectory() as tmp:
                work = Path(tmp)
                env = _make_mock_launcher_env(work, mock_wine)
                env["DXMT9_SFIV_LAUNCH"] = "auto"
                env["DXMT9_SFIV_CLOSE_AFTER_SAVE"] = close_after_save
                env["MOCK_RESULT_TEXT"] = SAMPLE_SFIV_RESULT
                (work / "dxmt9.log").write_text(_sfiv_result_log())

                result = subprocess.run(
                    ["bash", str(work / "launchers/app-d3d9-sfiv-benchmark.sh")],
                    capture_output=True, text=True, env=env,
                )

                self.assertEqual(result.returncode, 0, result.stderr)
                calls = (work / "wine.calls").read_text()
                self.assertIn("sendkey --window STREET FIGHTER IV Benchmark "
                              "--exe StreetFighterIV_Benchmark.exe --vk 0x58", calls)
                self.assertIn("[sfiv-result] stage=detected", result.stdout)
                self.assertIn("[sfiv-result] status=saved file=sfiv_result.txt", result.stdout)
                saved = work / "sfiv_result.txt"
                self.assertTrue(saved.is_file())
                self.assertEqual(saved.read_bytes(), SAMPLE_SFIV_RESULT.encode("utf-8"))
                self.assertEqual(list((work / "drive_c").glob("sfiv-result-*.txt")), [])
                close_line = "close --window STREET FIGHTER IV Benchmark"
                if close_after_save == "1":
                    self.assertIn(close_line, calls)
                else:
                    self.assertNotIn(close_line, calls)

    def test_auto_save_disabled_and_non_foreground_skip(self):
        mock_wine = (
            '#!/bin/bash\n'
            'printf "%s %s\\n" "$WINEPREFIX" "$*" >> "$WINEPREFIX/wine.calls"\n'
            'echo "$WINEPREFIX $*"\n'
            'shift\n'
            'if [[ "$1" == "dump" || "$1" == "sendkey" ]]; then\n'
            '  exit 1\n'
            'fi\n'
            'if [[ "$1" == "wait" && "$*" == *"Save As"* ]]; then\n'
            '  exit 1\n'
            'fi\n'
            'exit 0\n'
        )
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            env = _make_mock_launcher_env(work, mock_wine)
            env["DXMT9_SFIV_LAUNCH"] = "auto"
            env["DXMT9_SFIV_SAVE_RESULT"] = "0"
            (work / "dxmt9.log").write_text(_sfiv_result_log())

            disabled = subprocess.run(
                ["bash", str(work / "launchers/app-d3d9-sfiv-benchmark.sh")],
                capture_output=True, text=True, env=env,
            )
            self.assertEqual(disabled.returncode, 0, disabled.stderr)
            disabled_calls = (work / "wine.calls").read_text()
            self.assertNotIn("sendkey", disabled_calls)
            self.assertNotIn("[sfiv-result]", disabled.stdout)

            (work / "wine.calls").unlink()
            env["DXMT9_SFIV_SAVE_RESULT"] = "1"
            skipped = subprocess.run(
                ["bash", str(work / "launchers/app-d3d9-sfiv-benchmark.sh")],
                capture_output=True, text=True, env=env,
            )
            self.assertEqual(skipped.returncode, 0, skipped.stderr)
            skipped_calls = (work / "wine.calls").read_text()
            self.assertIn("sendkey --window STREET FIGHTER IV Benchmark "
                          "--exe StreetFighterIV_Benchmark.exe --vk 0x58", skipped_calls)
            self.assertIn("[sfiv-result] status=skipped reason=window-not-foreground",
                          skipped.stdout)
            self.assertNotIn("status=fail", skipped.stdout + skipped.stderr)

    def test_parse_and_extract_sfiv_result(self):
        parsed = run_experiment.parse_sfiv_result_text(SAMPLE_SFIV_RESULT)
        self.assertEqual(parsed, {
            "file": "sfiv_result.txt",
            "score": 26793,
            "average_fps": 265.16,
            "os": "Windows XP Professional",
            "cpu": "Apple Silicon",
            "memory": "4095MB",
            "graphics_card": "NVIDIA GeForce GTX 480",
            "display_setting": "1280x800 60Hz",
        })
        self.assertIsNone(run_experiment.parse_sfiv_result_text("SCORE: abc\nAVERAGE: 10FPS\n"))
        self.assertIsNone(run_experiment.parse_sfiv_result_text("SCORE: 100\nAVERAGE: 0.00FPS\n"))
        self.assertIsNone(run_experiment.parse_sfiv_result_text("SCORE: 100\nAVERAGE: nanFPS\n"))
        self.assertIsNone(run_experiment.parse_sfiv_result_text("only garbage"))

        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            self.assertIsNone(run_experiment.extract_sfiv_result(out))
            target = out / "real.txt"
            target.write_bytes(SAMPLE_SFIV_RESULT.encode("utf-8"))
            link = out / "sfiv_result.txt"
            link.symlink_to(target)
            self.assertIsNone(run_experiment.extract_sfiv_result(out))
            link.unlink()
            link.write_bytes(SAMPLE_SFIV_RESULT.encode("utf-8"))
            extracted = run_experiment.extract_sfiv_result(out)
            self.assertIsNotNone(extracted)
            assert extracted is not None
            self.assertEqual(extracted["score"], 26793)
            self.assertEqual(extracted["average_fps"], 265.16)


if __name__ == "__main__":
    unittest.main()
