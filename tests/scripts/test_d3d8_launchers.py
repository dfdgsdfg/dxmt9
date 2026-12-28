"""Offline contract tests for native Direct3D 8.1 benchmark launchers."""

from __future__ import annotations

import os
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from scripts.run_apps.run_experiment import load_catalogue  # noqa: E402

D3D8_APPS = (
    "app-d3d8-3dmark2001se",
    "app-d3d8-ffxi-bench3",
    "app-d3d8-ut2003-demo",
    "app-d3d8-x2-rolling-demo",
    "app-d3d8-codecreatures",
)


class D3D8LauncherContractTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.launchers_dir = self.root / "launchers"
        self.launchers_dir.mkdir(parents=True)
        for name in ("d3d8_common.sh", *(f"{app}.sh" for app in D3D8_APPS)):
            src = ROOT / "experiments/launchers" / name
            dst = self.launchers_dir / name
            shutil.copy2(src, dst)

        (self.launchers_dir / "common.sh").write_text(
            f'exp_repo_root="{self.root}"\n'
            'exp_stage_dxmt9() { echo "STAGED_DXMT9=1"; }\n'
            'exp_run_wine_binary() {\n'
            '  echo "WORKDIR=${DXMT9_EXPERIMENT_WORKDIR:-}"\n'
            '  echo "OVERRIDES=${DXMT9_EXPERIMENT_WINE_DLLOVERRIDES:-}"\n'
            '  echo "VSYNC=${DXMT9_DISABLE_VSYNC:-}"\n'
            '  for a in "$@"; do printf "ARG=%s\\n" "$a"; done\n'
            '}\n'
        )

        # Symlink the repo's real uv-managed Python launcher so marker clearing runs offline.
        scripts_dir = self.root / "scripts"
        scripts_dir.mkdir(parents=True)
        (scripts_dir / "run_python.sh").write_text(
            f'#!/usr/bin/env bash\nexec bash "{ROOT / "scripts/run_python.sh"}" "$@"\n'
        )
        (scripts_dir / "run_python.sh").chmod(0o755)

        self.prefix = self.root / "prefix"
        self.prefix.mkdir()
        self.output_dir = self.root / "output"
        self.output_dir.mkdir()

        self.fake_d3d8 = self.root / "build-win32-x86-builtin/src/d3d8/d3d8.dll"
        self.fake_d3d8.parent.mkdir(parents=True)
        payload = bytearray(b"\x00" * 0x100)
        payload[0x40:0x50] = b"Wine builtin DLL"
        payload[0x50:0x60] = b"0123456789abcdef"
        self.fake_d3d8_bytes = bytes(payload)
        self.fake_d3d8.write_bytes(self.fake_d3d8_bytes)

        self.apps_root = self.root / "experiments/apps_3rd"
        for sub in (
            "app-d3d9-3dmark2001se",
            "app-d3d9-ffxi-bench3",
            "app-d3d8-ut2003-demo/System",
            "app-d3d8-ut2003-demo/Benchmark/Results",
            "app-d3d8-ut2003-demo/Benchmark/CSVs",
            "app-d3d8-x2-rolling-demo",
            "app-d3d8-codecreatures/content",
        ):
            (self.apps_root / sub).mkdir(parents=True, exist_ok=True)

    def run_launcher(self, app: str, **overrides: str) -> subprocess.CompletedProcess[str]:
        env = {k: v for k, v in os.environ.items() if not k.startswith("DXMT9_")}
        env.update(
            DXMT9_EXPERIMENT_PREFIX=str(self.prefix),
            DXMT9_EXPERIMENT_OUTPUT_DIR=str(self.output_dir),
            DXMT9_EXPERIMENT_LOG=str(self.output_dir / "dxmt9.log"),
            DXMT9_EXPERIMENT_BINARY="target.exe",
        )
        env.update(overrides)
        return subprocess.run(
            ["/bin/bash", str(self.launchers_dir / f"{app}.sh")],
            env=env,
            capture_output=True,
            text=True,
        )

    @staticmethod
    def parse_output(stdout: str) -> tuple[dict[str, str], list[str]]:
        kv: dict[str, str] = {}
        args: list[str] = []
        for line in stdout.splitlines():
            if line.startswith("ARG="):
                args.append(line[4:])
            elif "=" in line and not line.startswith("["):
                k, v = line.split("=", 1)
                kv[k] = v
        return kv, args

    def test_catalogue_entries_and_executable_launchers(self):
        apps = {a.name: a for a in load_catalogue(ROOT / "experiments/CATALOGUE.toml")}
        prefixes = set()
        for name in D3D8_APPS:
            self.assertIn(name, apps)
            app = apps[name]
            self.assertIn("d3d8-native", app.features)
            self.assertEqual(app.wine_id, "hadron-0.4.1")
            self.assertEqual(app.launcher_env.get("DXMT9_D3D8_MODE"), "dxmt9")
            self.assertEqual(app.launcher_env.get("WINEESYNC"), "0")
            self.assertTrue(app.launcher_path.is_file(), app.launcher_path)
            mode = app.launcher_path.stat().st_mode
            self.assertTrue(mode & stat.S_IXUSR, f"launcher not executable: {app.launcher_path}")
            prefixes.add(app.name)
        self.assertEqual(len(prefixes), len(D3D8_APPS))

    def test_dxmt9_mode_stages_and_clears_builtin_marker_without_mutating_source(self):
        proc = self.run_launcher("app-d3d8-ffxi-bench3", DXMT9_D3D8_MODE="dxmt9")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        kv, args = self.parse_output(proc.stdout)
        self.assertEqual(kv["STAGED_DXMT9"], "1")
        self.assertEqual(kv["OVERRIDES"], "d3d8=n;d3d9,winemetal_dxmt9=n,b;mscoree,mshtml,winemenubuilder.exe=")
        self.assertEqual(args[0], "target.exe")

        staged = self.prefix / "drive_c/windows/syswow64/d3d8.dll"
        self.assertTrue(staged.is_file())
        staged_bytes = staged.read_bytes()
        self.assertEqual(staged_bytes[0x40:0x60], b"\x00" * 32)
        self.assertEqual(self.fake_d3d8.read_bytes(), self.fake_d3d8_bytes)

    def test_wined3d_and_dxwrapper_and_invalid_modes(self):
        # Remove fake d3d8.dll to prove wined3d mode does not require it.
        self.fake_d3d8.unlink()
        proc = self.run_launcher("app-d3d8-ffxi-bench3", DXMT9_D3D8_MODE="wined3d")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        kv, _ = self.parse_output(proc.stdout)
        self.assertNotIn("STAGED_DXMT9", kv)
        self.assertEqual(kv["OVERRIDES"], "d3d8=b;d3d9=b;mscoree,mshtml,winemenubuilder.exe=")

        proc = self.run_launcher("app-d3d8-ffxi-bench3", DXMT9_D3D8_MODE="dxwrapper")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        kv, _ = self.parse_output(proc.stdout)
        self.assertEqual(kv["STAGED_DXMT9"], "1")
        self.assertEqual(kv["OVERRIDES"], "d3d9,winemetal_dxmt9=n,b;d3d8=n,b;mscoree,mshtml,winemenubuilder.exe=")

        proc = self.run_launcher("app-d3d8-ffxi-bench3", DXMT9_D3D8_MODE="bogus")
        self.assertEqual(proc.returncode, 2)

    def test_shadowing_dlls_fail_closed_in_dxmt9_mode(self):
        cases = (
            ("app-d3d8-3dmark2001se", "app-d3d9-3dmark2001se/d3d8.dll"),
            ("app-d3d8-ffxi-bench3", "app-d3d9-ffxi-bench3/dxwrapper.ini"),
            ("app-d3d8-ut2003-demo", "app-d3d8-ut2003-demo/System/d3d8.dll"),
            ("app-d3d8-x2-rolling-demo", "app-d3d8-x2-rolling-demo/dxwrapper.dll"),
            ("app-d3d8-codecreatures", "app-d3d8-codecreatures/content/d3d8.dll"),
        )
        for app, rel in cases:
            with self.subTest(app=app, rel=rel):
                shadow = self.apps_root / rel
                shadow.write_bytes(b"shadow")
                proc = self.run_launcher(app, DXMT9_D3D8_MODE="dxmt9")
                shadow.unlink()
                self.assertEqual(proc.returncode, 2, proc.stdout)
                self.assertIn("would shadow dxmt9 d3d8.dll", proc.stderr)

    def test_3dmark2001se_modes_and_dry_run(self):
        for mode, expected in (("benchmark", ["/benchmark"]), ("demo", ["/demo"]), ("gui", [])):
            proc = self.run_launcher("app-d3d8-3dmark2001se", DXMT9_3DMARK2001_MODE=mode)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            _, args = self.parse_output(proc.stdout)
            self.assertEqual(args, ["target.exe", *expected])

        dry = self.run_launcher("app-d3d8-3dmark2001se", DXMT9_D3D8_DRY_RUN="1", DXMT9_3DMARK2001_MODE="demo")
        self.assertEqual(dry.returncode, 0, dry.stderr)
        self.assertNotIn("STAGED_DXMT9", dry.stdout)
        self.assertIn("args=/demo", dry.stdout)

    def test_ffxi_modes_and_invalid_mode(self):
        high = self.run_launcher("app-d3d8-ffxi-bench3", DXMT9_FFXI_BENCH_MODE="high")
        self.assertEqual(high.returncode, 0, high.stderr)
        _, args = self.parse_output(high.stdout)
        self.assertEqual(args, ["target.exe", "-filemode", "1", "-bench1", "-kb", "-intel", "-fbuf", "1", "-bbuf", "1", "-mipmap", "2"])

        low = self.run_launcher("app-d3d8-ffxi-bench3", DXMT9_FFXI_BENCH_MODE="low")
        self.assertEqual(low.returncode, 0, low.stderr)
        _, args = self.parse_output(low.stdout)
        self.assertEqual(args, ["target.exe", "-filemode", "1", "-bench0", "-kb", "-intel", "-fbuf", "0", "-bbuf", "0"])

        bad = self.run_launcher("app-d3d8-ffxi-bench3", DXMT9_FFXI_BENCH_MODE="ultra")
        self.assertEqual(bad.returncode, 2)

    def test_ut2003_lanes_overrides_and_result_collection(self):
        default_run = self.run_launcher("app-d3d8-ut2003-demo")
        self.assertEqual(default_run.returncode, 0, default_run.stderr)
        kv, args = self.parse_output(default_run.stdout)
        self.assertTrue(kv["WORKDIR"].endswith("/app-d3d8-ut2003-demo/Benchmark"))
        self.assertIn("-seconds=77", args)
        self.assertIn("dm-antalus?game=engine.gameinfo", args)

        asbestos = self.run_launcher("app-d3d8-ut2003-demo", DXMT9_UT2003_LANE="flyby-asbestos")
        self.assertEqual(asbestos.returncode, 0, asbestos.stderr)
        _, args = self.parse_output(asbestos.stdout)
        self.assertIn("-seconds=71", args)
        self.assertIn("dm-asbestos?game=engine.gameinfo", args)

        bench_log = self.apps_root / "app-d3d8-ut2003-demo/Benchmark/Results/benchmark.log"
        bench_log.write_text("dm-antalus\r\nScore = 123.45\r\n")
        csv_file = self.apps_root / "app-d3d8-ut2003-demo/Benchmark/CSVs/run.csv"
        csv_file.write_text("fps\n123.45\n")
        bot = self.run_launcher(
            "app-d3d8-ut2003-demo",
            DXMT9_UT2003_LANE="botmatch-citadel",
            DXMT9_UT2003_SECONDS="30",
            DXMT9_UT2003_DETAIL="max",
        )
        self.assertEqual(bot.returncode, 0, bot.stderr)
        _, args = self.parse_output(bot.stdout)
        self.assertIn("-seconds=30", args)
        self.assertIn(r"-exec=..\Benchmark\Stuff\botmatchexec.txt", args)
        self.assertIn(r"INI=..\Benchmark\Stuff\MaxDetail.ini", args)
        self.assertIn(r"USERINI=..\Benchmark\Stuff\MaxDetailUser.ini", args)
        self.assertIn("Score = 123.45", bot.stdout)
        self.assertTrue((self.output_dir / "benchmark-results/benchmark.log").is_file())
        self.assertTrue((self.output_dir / "benchmark-results/run.csv").is_file())

    def test_x2_modes_and_result_collection(self):
        bench = self.run_launcher("app-d3d8-x2-rolling-demo")
        self.assertEqual(bench.returncode, 0, bench.stderr)
        _, args = self.parse_output(bench.stdout)
        self.assertEqual(args, ["target.exe", "-noabout", "-profi", "-x", "1024", "-y", "768", "-z", "32", "-fullscreen"])

        xperf = self.apps_root / "app-d3d8-x2-rolling-demo/xperf.txt"
        xperf.write_text("Overall average framerate: 42.500 fps\r\n")
        demo = self.run_launcher(
            "app-d3d8-x2-rolling-demo",
            DXMT9_X2_MODE="demo",
            DXMT9_X2_RES="800x600",
            DXMT9_X2_DISPLAY="window",
        )
        self.assertEqual(demo.returncode, 0, demo.stderr)
        _, args = self.parse_output(demo.stdout)
        self.assertEqual(args, ["target.exe", "-noabout", "-x", "800", "-y", "600", "-z", "32", "-window"])
        self.assertIn("Overall average framerate: 42.500 fps", demo.stdout)
        self.assertTrue((self.output_dir / "benchmark-results/xperf.txt").is_file())

    def test_codecreatures_startconfig_and_result_collection(self):
        usb = self.apps_root / "app-d3d8-codecreatures/content/usb.ccb"
        usb.write_text("1234.0\r\n")
        proc = self.run_launcher(
            "app-d3d8-codecreatures",
            DXMT9_CODECREATURES_RES="1280x1024",
            DXMT9_CODECREATURES_AA="2",
            DXMT9_CODECREATURES_LDSCREEN="1",
            DXMT9_CODECREATURES_DISABLE_MUSIC="0",
            DXMT9_CODECREATURES_NO_CREDITS="1",
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        kv, args = self.parse_output(proc.stdout)
        self.assertTrue(kv["WORKDIR"].endswith("/app-d3d8-codecreatures/content"))
        self.assertEqual(args, ["target.exe"])
        cfg = (self.apps_root / "app-d3d8-codecreatures/content/StartConfig.txt").read_bytes()
        self.assertEqual(
            cfg,
            b"[Start]\r\nLDScreen=1\r\nScreenWidth=1280\r\nScreenHeight=1024\r\n"
            b"AntiAliasing=2\r\nDisableMusic=false\r\nNoCredits=true\r\n",
        )
        self.assertIn("[codecreatures-d3d8] usb.ccb: 1234.0", proc.stdout)
        self.assertTrue((self.output_dir / "benchmark-results/usb.ccb").is_file())


if __name__ == "__main__":
    unittest.main()
