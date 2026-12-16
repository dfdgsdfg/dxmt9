"""Contract tests for the external 3DMark06 experiment lane."""

import os
import subprocess
import sys
import tomllib
import unittest
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
LAUNCHER = REPO_ROOT / "experiments/launchers/app-d3d9-3dmark06.sh"
CATALOGUE = REPO_ROOT / "experiments/CATALOGUE.toml"
RUNNER = REPO_ROOT / "scripts/run_apps/run_experiment.py"


def dry_run(**overrides: str) -> subprocess.CompletedProcess[str]:
    env = os.environ.copy()
    env.update(
        {
            "DXMT9_3DMARK06_DRY_RUN": "1",
            "DXMT9_EXPERIMENT_BINARY": "/tmp/3DMark06 Install/3DMark06.exe",
            "DXMT9_EXPERIMENT_WINE_BIN": "/tmp/fake wine/bin/wine",
        }
    )
    env.update(overrides)
    return subprocess.run(
        ["bash", str(LAUNCHER)],
        cwd=REPO_ROOT,
        env=env,
        text=True,
        capture_output=True,
        check=False,
    )


class ThreeDMark06LaneTests(unittest.TestCase):
    def autorun_probe(self, resolution: str, **overrides: str) -> subprocess.CompletedProcess[str]:
        import stat
        import tempfile

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            launcher_dir = root / "launchers"
            launcher_dir.mkdir()
            for name in ("app-d3d9-3dmark06.sh", "3dmark_lane_presets.sh"):
                (launcher_dir / name).write_bytes((LAUNCHER.parent / name).read_bytes())
            helper = root / "winctl"
            helper.write_text(r"""#!/bin/bash
case "$1" in
  wait)
    if [[ "$*" == *'Save As'* && "${DXMT9_TEST_SAVE_DIALOG:-ok}" == missing ]]; then exit 1; fi
    # Wine titles the dialog in the host language.
    if [[ "$*" == *'Save As'* && "${LC_ALL:-$LANG}" != en_US.UTF-8 ]]; then exit 1; fi
    echo 'window-ready'
    ;;
  dump)
    if [[ "$*" == *'Save As'* ]]; then
      echo 'hwnd=0x4 class="#32770" id=0 pid=1 visible=1 enabled=1 rect=0,0,1,1 text="Save As"'
      echo '  hwnd=0x5 class="Edit" id=1148 pid=1 visible=1 enabled=1 rect=0,0,1,1 text=""'
    elif [[ "$*" == *'Select Tests'* ]]; then
      # The dialog closes on the second OK when the first click is lost.
      if [[ -f "$DXMT9_TEST_ACTIONS" ]] &&
         (( $(grep -c select-open "$DXMT9_TEST_ACTIONS") > 0 )) &&
         (( $(grep -c select-ok "$DXMT9_TEST_ACTIONS") < ${DXMT9_TEST_SELECT_OKS:-1} )); then
        echo 'hwnd=0x6 text="Select Tests"'
      else
        echo 'error: no top-level window matching "Select Tests"' >&2
        exit 1
      fi
    else
      echo 'hwnd=0x1 class="Afx" id=0 pid=1 visible=1 enabled=0 rect=0,0,1,1 text="3DMark06 - Advanced Edition"'
      if [[ "${DXMT9_TEST_RESOLUTION_DELAY:-0}" == 1 && ! -f "$DXMT9_TEST_DUMP_COUNT" ]]; then
        touch "$DXMT9_TEST_DUMP_COUNT"
        exit 0
      fi
      printf '  hwnd=0x2 class="Static" id=-1 pid=1 visible=1 enabled=1 rect=0,0,1,1 text="%s"\n' "$DXMT9_TEST_RESOLUTION"
    fi
    ;;
  click)
    if [[ "$*" == *'3DMark Score'* ]]; then
      echo score-click >> "$DXMT9_TEST_ACTIONS"
    elif [[ "$*" == *'Select Tests --control-id 22' ]]; then
      echo select-clear >> "$DXMT9_TEST_ACTIONS"
    elif [[ "$*" == *'Select Tests --control-id 1' ]]; then
      echo select-ok >> "$DXMT9_TEST_ACTIONS"
    elif [[ "$*" == *'--control-id 35' ]]; then
      echo select-open >> "$DXMT9_TEST_ACTIONS"
    else
      echo run-click >> "$DXMT9_TEST_ACTIONS"
    fi
    echo 'run-click'
    echo 'hwnd=0x3 enabled=0'
    ;;
  click-controlxy) echo "select-row $*" >> "$DXMT9_TEST_ACTIONS" ;;
  settext) echo "$*" >> "$DXMT9_TEST_ACTIONS" ;;
  command)
    filename="${DXMT9_TEST_RESULT_BASENAME:?}"
    grep -Fq -- "--text C:\\$filename" "$DXMT9_TEST_ACTIONS" || exit 1
    printf 'fake official result' > "$DXMT9_EXPERIMENT_PREFIX/drive_c/$filename"
    echo save-command >> "$DXMT9_TEST_ACTIONS"
    ;;
  close) echo close >> "$DXMT9_TEST_ACTIONS" ;;
  *) echo "unexpected helper call: $*" >&2; exit 2 ;;
esac
""")
            helper.chmod(helper.stat().st_mode | stat.S_IXUSR)
            wine = root / "wine"
            wine.write_text('#!/bin/bash\nexec "$@"\n')
            wine.chmod(wine.stat().st_mode | stat.S_IXUSR)
            (launcher_dir / "common.sh").write_text(
                f"exp_repo_root={str(root)!r}\n"
                f"exp_winctl_binary() {{ printf '%s\\n' {str(helper)!r}; }}\n"
                "exp_stage_dxmt9() { :; }\n"
                "exp_run_wine_binary() { wait \"$dxmt_3dmark06_autorun_pid\"; }\n"
                "sleep() { :; }\n"
            )
            actions = root / "actions.log"
            env = os.environ.copy()
            prefix = root / "prefix"
            (prefix / "drive_c").mkdir(parents=True)
            env.update(
                {
                    "DXMT9_3DMARK06_AUTORUN": "1",
                    "DXMT9_3DMARK06_LANE": "graphics",
                    "DXMT9_3DMARK06_AUTORUN_SETTLE_SEC": "0",
                    "DXMT9_3DMARK06_AUTORUN_ATTEMPTS": "1",
                    "DXMT9_EXPERIMENT_BINARY": str(root / "3DMark06.exe"),
                    "DXMT9_EXPERIMENT_WINE_BIN": str(wine),
                    "DXMT9_EXPERIMENT_PREFIX": str(prefix),
                    "DXMT9_TEST_RESOLUTION": resolution,
                    "DXMT9_TEST_ACTIONS": str(actions),
                    "DXMT9_TEST_DUMP_COUNT": str(root / "dump-count"),
                    "DXMT9_TEST_RESULT_BASENAME": "suite-gt1.3dr",
                }
            )
            env.update(overrides)
            if overrides.get("DXMT9_TEST_PREEXISTING") == "prefix":
                result_file = "existing.3dr"
                (prefix / "drive_c" / result_file).write_text("keep-existing")
            elif overrides.get("DXMT9_TEST_PREEXISTING") == "workdir":
                result_file = "existing.3dr"
                (root / result_file).write_text("keep-existing")
            result = subprocess.run(
                ["bash", str(launcher_dir / "app-d3d9-3dmark06.sh")],
                cwd=REPO_ROOT,
                env=env,
                text=True,
                capture_output=True,
                check=False,
            )
            self.actions = actions.read_text().splitlines() if actions.exists() else []
            return result

    def test_lost_selection_click_is_retried_from_a_cleared_tree(self) -> None:
        result = self.autorun_probe(
            "1280 x 800", DXMT9_3DMARK06_LANE="gt2", DXMT9_TEST_SELECT_OKS="2"
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("test selection attempt 1/3 incomplete", result.stderr)
        self.assertIn("[3dmark06-autorun] benchmark started", result.stdout)
        steps = [a.split()[0] for a in self.actions if a.startswith("select-")]
        attempt = ["select-clear", "select-row", "select-ok"]
        self.assertEqual(steps, ["select-open", *attempt, *attempt])
        self.assertTrue(all(a.endswith("--y 34") for a in self.actions if a.startswith("select-row")))

    def test_unclosed_selection_dialog_does_not_start_the_benchmark(self) -> None:
        result = self.autorun_probe(
            "1280 x 800", DXMT9_3DMARK06_LANE="gt2", DXMT9_TEST_SELECT_OKS="99"
        )
        self.assertIn("status=fail stage=select-tests reason=attempts-exhausted", result.stderr)
        self.assertNotIn("benchmark started", result.stdout)

    def test_save_dialog_is_english_on_a_localized_host(self) -> None:
        for host in ({"LANG": "ko_KR.UTF-8"}, {"LC_ALL": "ko_KR.UTF-8"}):
            with self.subTest(host=host):
                result = self.autorun_probe(
                    "1280 x 800", DXMT9_3DMARK06_RESULT_FILE=r"C:\suite-gt1.3dr", **host
                )
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("status=saved file=suite-gt1.3dr", result.stdout)

    def test_catalogue_declares_bounded_external_d3d9_lane(self) -> None:
        with CATALOGUE.open("rb") as handle:
            entries = tomllib.load(handle)["app"]
        entry = next(item for item in entries if item["name"] == "app-d3d9-3dmark06")

        self.assertEqual(entry["source_kind"], "external-application")
        self.assertEqual(entry["license_scope"], "external-not-vendored")
        self.assertEqual(entry["wine_id"], "hadron-0.4.1")
        self.assertTrue(entry["require_positive_timeout"])
        self.assertGreater(entry["run_timeout_sec"], 0)
        self.assertTrue({"d3d9", "sm2", "sm3", "hdr"}.issubset(entry["features"]))
        self.assertNotIn("prefixs/", entry["binary"])
        self.assertTrue(os.access(LAUNCHER, os.X_OK))

    def test_default_plan_is_one_sm2_graphics_test(self) -> None:
        result = dry_run()

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("[3dmark-lane] product=06 lane=gt1 source=preset", result.stdout)
        self.assertIn("args=-gt1 -nosplash -nosysteminfo -noscreens -nojit", result.stdout)
        self.assertIn("workdir=/tmp/3DMark06 Install", result.stdout)

    def test_named_presets_cover_every_supported_lane_class(self) -> None:
        expected = {
            "gt2": "-gt2",
            "sm2": "-gt1 -gt2",
            "hdr1": "-hdr1",
            "hdr2": "-hdr2",
            "hdr": "-hdr1 -hdr2",
            "graphics": "-gtall",
            "cpu1": "-cpu1",
            "cpu2": "-cpu2",
            "cpu": "-cpuall",
            "score": "-gtall -cpuall",
            "feature": "-featureall",
            "batch": "-batchall",
            "all": "-gtall -cpuall -featureall -batchall",
        }

        for lane, selection in expected.items():
            with self.subTest(lane=lane):
                result = dry_run(DXMT9_3DMARK06_LANE=lane)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn(
                    f"[3dmark-lane] product=06 lane={lane} source=preset",
                    result.stdout,
                )
                self.assertIn(
                    f"args={selection} -nosplash -nosysteminfo -noscreens -nojit",
                    result.stdout,
                )

    def test_raw_args_override_is_reported_as_custom(self) -> None:
        result = dry_run(
            DXMT9_3DMARK06_LANE="cpu",
            DXMT9_3DMARK06_ARGS="-hdr1 -nosplash",
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("[3dmark-lane] product=06 lane=custom source=args", result.stdout)
        self.assertIn("args=-hdr1 -nosplash -nojit", result.stdout)
        self.assertNotIn("args=-gt1", result.stdout)

    def test_nojit_is_unique_for_custom_args_and_precedes_result_file(self) -> None:
        result = dry_run(
            DXMT9_3DMARK06_ARGS="-nojit -gt2 -nojit old.3dr",
            DXMT9_3DMARK06_RESULT_FILE="current.3dr",
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        args_line = next(line for line in result.stdout.splitlines() if line.startswith("[3dmark06-dry-run] args="))
        self.assertEqual(args_line.count("-nojit"), 1, args_line)
        self.assertLess(args_line.index("-nojit"), args_line.index("current.3dr"))
        self.assertTrue(args_line.endswith("current.3dr"), args_line)

    def test_autorun_requires_visible_1280x800_resolution_before_clicking(self) -> None:
        good = self.autorun_probe("1280 x 800")
        self.assertEqual(good.returncode, 0, good.stderr)
        self.assertIn(
            "[3dmark06-resolution] source=visible-main-window requested=1280x800 observed=1280x800 status=pass",
            good.stdout,
        )
        self.assertIn("run-click", good.stdout)

        delayed = self.autorun_probe(
            "1280 x 800", DXMT9_TEST_RESOLUTION_DELAY="1"
        )
        self.assertEqual(delayed.returncode, 0, delayed.stderr)
        self.assertIn("observed=1280x800 status=pass", delayed.stdout)

        for actual in ("1280 x 720", "resolution unavailable"):
            with self.subTest(actual=actual):
                bad = self.autorun_probe(actual)
                self.assertNotEqual(bad.returncode, 0)
                self.assertIn("status=fail", bad.stderr)
                self.assertNotIn("run-click", bad.stdout)

    def test_autorun_saves_requested_result_through_gui(self) -> None:
        result = self.autorun_probe(
            "1280 x 800", DXMT9_3DMARK06_RESULT_FILE=r"C:\suite-gt1.3dr"
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        args_line = next(line for line in result.stdout.splitlines() if line.startswith("[3dmark06] args="))
        self.assertNotIn(".3dr", args_line)
        self.assertEqual(args_line.split().count("-nojit"), 1)
        self.assertIn("[3dmark06-autorun] benchmark started", result.stdout)
        self.assertIn(
            "[3dmark06-result] status=saved file=suite-gt1.3dr bytes=20",
            result.stdout,
        )

    def test_save_as_target_does_not_reach_advanced_edition_escape_parser(self) -> None:
        path = r"C:\hadron-06-gt1.3dr"
        auto = dry_run(DXMT9_3DMARK06_AUTORUN="1", DXMT9_3DMARK06_RESULT_FILE=path)
        self.assertEqual(auto.returncode, 0, auto.stderr)
        self.assertNotIn(".3dr", auto.stdout)
        manual = dry_run(DXMT9_3DMARK06_AUTORUN="0", DXMT9_3DMARK06_RESULT_FILE=path)
        self.assertIn(path, manual.stdout)

    def test_autorun_result_save_fails_closed_for_unsafe_existing_or_missing_dialog(self) -> None:
        unsafe = self.autorun_probe(
            "1280 x 800", DXMT9_3DMARK06_RESULT_FILE=r"C:\dir\unsafe.3dr"
        )
        self.assertEqual(unsafe.returncode, 0, unsafe.stderr)
        self.assertIn(r"args=-gtall -nosplash -nosysteminfo -noscreens -nojit C:\dir\unsafe.3dr", unsafe.stdout)
        self.assertNotIn("[3dmark06-result]", unsafe.stdout)

        existing = self.autorun_probe(
            "1280 x 800",
            DXMT9_3DMARK06_RESULT_FILE=r"C:\existing.3dr",
            DXMT9_TEST_PREEXISTING="prefix",
        )
        self.assertNotEqual(existing.returncode, 0)
        self.assertIn("[3dmark06-result] status=fail stage=preflight reason=already-exists", existing.stderr)
        self.assertNotIn("status=saved", existing.stdout)

        existing_workdir = self.autorun_probe(
            "1280 x 800",
            DXMT9_3DMARK06_RESULT_FILE=r"C:\existing.3dr",
            DXMT9_TEST_PREEXISTING="workdir",
        )
        self.assertEqual(existing_workdir.returncode, 2)
        self.assertIn("reason=already-exists", existing_workdir.stderr)
        self.assertNotIn("benchmark started", existing_workdir.stdout)

        missing = self.autorun_probe(
            "1280 x 800",
            DXMT9_3DMARK06_RESULT_FILE=r"C:\missing-dialog.3dr",
            DXMT9_TEST_SAVE_DIALOG="missing",
        )
        self.assertNotEqual(missing.returncode, 0)
        self.assertIn("[3dmark06-result] status=fail stage=save-dialog reason=dialog-timeout", missing.stderr)

    def test_invalid_named_preset_fails_before_staging(self) -> None:
        result = dry_run(DXMT9_3DMARK06_LANE="gt3")

        self.assertEqual(result.returncode, 2)
        self.assertIn("unknown 3DMark06 lane 'gt3'", result.stderr)

    def test_result_file_is_the_last_positional_argument(self) -> None:
        result = dry_run(
            DXMT9_3DMARK06_LANE="gt2",
            DXMT9_3DMARK06_RESULT_FILE="dxmt9_gt2.3dr",
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        args_line = next(
            line for line in result.stdout.splitlines() if line.startswith("[3dmark06-dry-run] args=")
        )
        self.assertTrue(args_line.endswith(" dxmt9_gt2.3dr"), args_line)

    def test_manual_c_drive_result_path_remains_cli_only(self) -> None:
        result = dry_run(
            DXMT9_3DMARK06_AUTORUN="0",
            DXMT9_3DMARK06_RESULT_FILE=r"C:\manual-result.3dr",
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        args_line = next(
            line for line in result.stdout.splitlines() if line.startswith("[3dmark06-dry-run] args=")
        )
        self.assertTrue(args_line.endswith(r" C:\manual-result.3dr"), args_line)
        self.assertNotIn("[3dmark06-result]", result.stdout)

    def test_catalogue_runner_rejects_disabled_timeout(self) -> None:
        result = subprocess.run(
            [
                sys.executable,
                str(RUNNER),
                "run",
                "app-d3d9-3dmark06",
                "--timeout",
                "0",
            ],
            cwd=REPO_ROOT,
            text=True,
            capture_output=True,
            check=False,
        )

        self.assertEqual(result.returncode, 2)
        self.assertIn("app-d3d9-3dmark06: --timeout must be positive", result.stderr)


if __name__ == "__main__":
    unittest.main()
