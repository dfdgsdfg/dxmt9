"""Contract tests for canonical 3DMark05 lanes and lane identity output."""

import os
import stat
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from scripts.run_apps import run_experiment  # noqa: E402


LAUNCHER = REPO_ROOT / "experiments/launchers/app-d3d9-3dmark05.sh"


class ThreeDMark05LaneTests(unittest.TestCase):
    def test_catalogue_installs_below_drive_root_for_boost_filesystem(self):
        app = next(app for app in run_experiment.load_catalogue(run_experiment.CATALOGUE_PATH)
                   if app.name == "app-d3d9-3dmark05")
        self.assertEqual(app.binary_path.relative_to(REPO_ROOT / "experiments/apps_3rd" / app.name),
                         Path("3DMark05/3DMark05.exe"))

    def run_direct(self, **overrides: str) -> subprocess.CompletedProcess[str]:
        with tempfile.TemporaryDirectory() as temp_dir:
            root = Path(temp_dir)
            prefix = root / "prefix"
            wine_root = root / "wine"
            exe = (
                prefix
                / "drive_c/Program Files (x86)/Futuremark/3DMark05/3DMark05.exe"
            )
            wine_bin = wine_root / "bin/wine"
            wineserver = wine_root / "bin/wineserver"
            exe.parent.mkdir(parents=True)
            wine_bin.parent.mkdir(parents=True)
            exe.write_bytes(b"")
            if overrides.get("DXMT9_TEST_ARM_WINE") == "1":
                exe.unlink()
                (wine_root / "lib/wine/aarch64-unix").mkdir(parents=True)
            if overrides.get("DXMT9_TEST_X86_WINE") == "1":
                (wine_root / "lib/wine/x86_64-unix").mkdir(parents=True)
            wine_bin.write_text(
                "#!/bin/sh\nprintf 'fake-wine'\n"
                "printf ' [provider=%s] [loader=%s] [dyld=%s]' \"$DXMT9_WINEMETAL_SO\" \"$WINELOADER\" \"$DYLD_LIBRARY_PATH\"\n"
                "for arg in \"$@\"; do printf ' <%s>' \"$arg\"; done\n"
                "printf '\\n'\n"
            )
            wineserver.write_text("#!/bin/sh\nexit 0\n")
            wine_bin.chmod(wine_bin.stat().st_mode | stat.S_IXUSR)
            wineserver.chmod(wineserver.stat().st_mode | stat.S_IXUSR)

            env = os.environ.copy()
            for key in (
                "DXMT9_3DMARK05_BINARY",
                "DXMT9_EXPERIMENT_BINARY",
                "DXMT9_3DMARK05_WORKDIR",
            ):
                env.pop(key, None)
            env.update(
                {
                    "DXMT9_EXPERIMENT_NAME": "3dmark05-lane-test",
                    "DXMT9_EXPERIMENT_PROFILE": "perf",
                    "DXMT9_3DMARK05_DIRECT": "1",
                    "DXMT9_3DMARK05_STAGE": "0",
                    "DXMT9_3DMARK05_KILL_SERVER": "0",
                    "DXMT9_3DMARK05_KILL_SERVER_ON_EXIT": "0",
                    "DXMT9_3DMARK05_AUTO_ENTER": "0",
                    "DXMT9_3DMARK05_REQUIRE_UNLOCKED": "0",
                    "DXMT9_3DMARK05_PREFIX": str(prefix),
                    "DXMT9_3DMARK05_WINE_ROOT": str(wine_root),
                    "DXMT9_3DMARK05_WINE_BIN": str(wine_bin),
                    "DXMT9_3DMARK05_WINESERVER": str(wineserver),
                    "DXMT9_3DMARK05_LOG": str(root / "3dmark05.log"),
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

    def test_default_is_bounded_gt1(self) -> None:
        result = self.run_direct()

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("[3dmark-lane] product=05 lane=gt1 source=preset", result.stdout)
        self.assertIn(
            "<-gt1> <-nosplash> <-nosysteminfo> <-noscreens> <-nojit>", result.stdout
        )

    def test_named_presets_cover_every_supported_lane_class(self) -> None:
        expected = {
            "gt2": "<-gt2>",
            "gt3": "<-gt3>",
            "graphics": "<-gtall>",
            "cpu1": "<-cpu1>",
            "cpu2": "<-cpu2>",
            "cpu": "<-cpuall>",
            "score": "<-gtall> <-cpuall>",
            "feature": "<-featureall>",
            "batch": "<-batchall>",
            "all": "<-gtall> <-cpuall> <-featureall> <-batchall>",
        }

        for lane, selection in expected.items():
            with self.subTest(lane=lane):
                result = self.run_direct(DXMT9_3DMARK05_LANE=lane)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn(
                    f"[3dmark-lane] product=05 lane={lane} source=preset",
                    result.stdout,
                )
                self.assertIn(selection, result.stdout)

    def test_raw_args_override_is_reported_as_custom(self) -> None:
        result = self.run_direct(
            DXMT9_3DMARK05_LANE="gt3",
            DXMT9_3DMARK05_ARGS="-cpu1 -nosplash",
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("[3dmark-lane] product=05 lane=custom source=args", result.stdout)
        self.assertIn("<-cpu1> <-nosplash> <-nojit>", result.stdout)
        self.assertNotIn("<-nosysteminfo>", result.stdout)

    def test_nojit_is_unique_and_precedes_the_result_file(self) -> None:
        result = self.run_direct(
            DXMT9_3DMARK05_ARGS="-nojit -gt2 -nojit old.3dr",
            DXMT9_3DMARK05_RESULT_FILE="current.3dr",
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        args_line = next(line for line in result.stdout.splitlines() if line.startswith("[3dmark05-direct] args="))
        self.assertEqual(args_line.count("-nojit"), 1, args_line)
        self.assertLess(args_line.index("-nojit"), args_line.index("current.3dr"))
        self.assertTrue(args_line.endswith("current.3dr"), args_line)

    def test_direct_dry_run_logs_nojit_and_result_order(self) -> None:
        result = self.run_direct(
            DXMT9_EXPERIMENT_NAME="",
            DXMT9_3DMARK05_DIRECT_DRY_RUN="1",
            DXMT9_3DMARK05_RESULT_FILE="current.3dr",
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        args_line = next(line for line in result.stdout.splitlines() if line.startswith("[3dmark05-dry-run] args="))
        self.assertEqual(args_line.count("-nojit"), 1, args_line)
        self.assertLess(args_line.index("-nojit"), args_line.index("current.3dr"))

    def test_auto_enter_defaults_off_when_result_file_is_set(self) -> None:
        result = self.run_direct(
            DXMT9_3DMARK05_AUTO_ENTER="",
            DXMT9_3DMARK05_RESULT_FILE="current.3dr",
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn("[3dmark05-auto-enter]", result.stdout)

    def test_auto_enter_can_be_opted_in_with_result_file(self) -> None:
        result = self.run_direct(
            DXMT9_3DMARK05_AUTO_ENTER="1",
            DXMT9_3DMARK05_RESULT_FILE="current.3dr",
            DXMT9_3DMARK05_ENTER_DELAY_SEC="0",
            DXMT9_3DMARK05_ENTER_COUNT="0",
            DXMT9_3DMARK05_FOCUS_KEEPALIVE_SEC="0",
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("[3dmark05-auto-enter]", result.stdout)

    def test_invalid_named_preset_fails_before_launch(self) -> None:
        result = self.run_direct(DXMT9_3DMARK05_LANE="hdr1")

        self.assertEqual(result.returncode, 2)
        self.assertIn("unknown 3DMark05 lane 'hdr1'", result.stderr)
        self.assertNotIn("fake-wine", result.stdout)

    def test_arm64_prefix_without_legacy_install_uses_shared_payload_path(self) -> None:
        result = self.run_direct(
            DXMT9_TEST_ARM_WINE="1",
            DXMT9_EXPERIMENT_BINARY="",
            DXMT9_3DMARK05_PREFIX="",
            DXMT9_EXPERIMENT_PREFIX="",
        )

        shared_binary = f"{REPO_ROOT}/experiments/apps_3rd/app-d3d9-3dmark05/3DMark05/3DMark05.exe"
        if result.returncode == 0:
            self.assertIn(f"<{shared_binary}>", result.stdout)
        else:
            self.assertEqual(result.returncode, 2)
            self.assertIn(f"missing 3DMark05 executable: {shared_binary}", result.stderr)

    def test_direct_selects_arm64_provider_and_loader_from_wine_root(self) -> None:
        with tempfile.TemporaryDirectory() as binary_dir:
            fake_exe = Path(binary_dir) / "3DMark05.exe"
            fake_exe.write_bytes(b"")
            result = self.run_direct(
                DXMT9_TEST_ARM_WINE="1",
                DXMT9_3DMARK05_BINARY=str(fake_exe),
                DXMT9_EXPERIMENT_WINE_HOST_ARCH="",
            )

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(
            f"[provider={REPO_ROOT}/build-arm64-builtin/src/winemetal/unix/winemetal_dxmt9.so]",
            result.stdout,
        )
        self.assertIn("[loader=", result.stdout)
        self.assertIn("/lib/wine/aarch64-unix provider=", result.stdout)

    def test_direct_selects_x86_64_provider_and_preserves_explicit_loader(self) -> None:
        result = self.run_direct(
            DXMT9_TEST_X86_WINE="1",
            WINELOADER="/custom/cx/wine-loader",
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(
            f"[provider={REPO_ROOT}/build-x86_64-builtin/src/winemetal/unix/winemetal_dxmt9.so]",
            result.stdout,
        )
        self.assertIn("[loader=/custom/cx/wine-loader]", result.stdout)
        self.assertIn("/lib/wine/x86_64-unix provider=", result.stdout)

    def test_result_identity_parser(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            log = Path(temp_dir) / "run.log"
            log.write_text(
                "prefix line\n"
                "[3dmark-lane] product=05 lane=cpu2 source=preset\n"
            )

            self.assertEqual(
                run_experiment.extract_3dmark_lane(log),
                {"product": "3dmark05", "name": "cpu2", "source": "preset"},
            )

    def test_non_3dmark_log_has_no_lane_identity(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            log = Path(temp_dir) / "run.log"
            log.write_text("[experiment] profile: name=perf source=default\n")

            self.assertIsNone(run_experiment.extract_3dmark_lane(log))


if __name__ == "__main__":
    unittest.main()
