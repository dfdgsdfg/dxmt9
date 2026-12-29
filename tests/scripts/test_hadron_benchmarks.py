"""Offline coverage for the ARM64 runtime, benchmark evidence and single-pass plan."""

from __future__ import annotations

import argparse
import contextlib
import hashlib
import io
import json
import os
import sys
import tempfile
import unittest
import zipfile
from dataclasses import replace
from pathlib import Path
from unittest import mock

from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from scripts.run_apps import run_experiment as runner
from scripts.run_apps.benchmark_conditions import COP_REQUIRED_SHADERS, TITLES, benchmark_conditions
from scripts.run_suites import run_d3d9_benchmarks as suite
from scripts.wine import bootstrap_prefix, resolve
from tests.scripts.test_wow64_stage import make_x86_pe


class HadronRuntimeTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name).resolve()
        entries = resolve.load_manifest(runner.DEFAULT_MANIFEST_PATH)
        self.hadron = next(w for w in entries if w.id == suite.HADRON_ENGINE_ID)
        self.cx = next(w for w in entries if w.id == "sikarugir-cx-24.0.7")
        self.apps = {a.name: a for a in runner.load_catalogue(runner.CATALOGUE_PATH)}
        self.wine = replace(self.hadron, path=self.root / "dist")
        (self.wine.path / "bin").mkdir(parents=True)
        (self.wine.path / "bin/wineloader").touch()
        (self.wine.path / "bin/wineloader").chmod(0o755)
        (self.wine.path / "bin/wine").symlink_to("wineloader")
        self.binary = self.root / "benchmark.exe"
        make_x86_pe(self.binary)

    def test_all_benchmarks_use_the_same_host_and_separate_prefixes(self):
        self.assertEqual(self.hadron.host_arch, "arm64")
        self.assertEqual(self.hadron.metal_surface_protocol, "legacy-macdrv-symbols:hadron-0.4.1")
        self.assertEqual(self.cx.host_arch, "x86_64")
        self.assertEqual(self.cx.runtime_env({"EXAMPLE": "1"}), {"EXAMPLE": "1"})
        for name in TITLES:
            app = self.apps[name]
            self.assertEqual(app.wine_id, self.hadron.id)
            self.assertIn(self.cx.id, app.wine_alternatives)
            self.assertTrue(app.binary_path.is_relative_to(bootstrap_prefix.APPS_3RD_ROOT / name))
            self.assertEqual(bootstrap_prefix.prefix_for(name, self.hadron),
                             bootstrap_prefix.PREFIXES_ROOT / self.hadron.id / name)
            self.assertEqual(bootstrap_prefix.prefix_for(name, self.cx), bootstrap_prefix.PREFIXES_ROOT / name)
        for invalid in (".", "..", "bad/path", ""):
            with self.assertRaises(ValueError):
                bootstrap_prefix.prefix_for(invalid, self.wine)

    def test_manifest_rejects_invalid_host_or_prefix_component(self):
        path = self.root / "manifest.toml"
        for wid, arch in (("invalid", "i386"), ("../bad", "arm64")):
            path.write_text(f'[[wine]]\nid="{wid}"\nsource="test"\nvariant="patched"\n'
                            f'path="/tmp"\nhost_arch="{arch}"\nmetal_surface_protocol="unsupported"\n')
            with self.assertRaises(resolve.ManifestError):
                resolve.load_manifest(path)

    def test_environment_binds_loader_and_preserves_explicit_sync_and_cache(self):
        base = {"WINESERVER": "other", "FEX_DISKCACHE": "0",
                "FEX_DYNAMICL1CACHE": "0", "WINEMSYNC": "1"}
        env = self.wine.runtime_env(base)
        self.assertEqual(base["WINESERVER"], "other")
        self.assertEqual(env["WINESERVER"], str(self.wine.path / "bin/wineserver"))
        self.assertEqual(env["WINELOADER"], str(self.wine.path / "bin/wine"))
        self.assertEqual(env["DYLD_LIBRARY_PATH"], str(self.wine.unix_dir))
        self.assertEqual(env["DYLD_FALLBACK_LIBRARY_PATH"], str(self.wine.path / "ext/lib"))
        self.assertEqual((env["WINEMSYNC"], env["WINEESYNC"], env["FEX_DISKCACHE"]), ("1", "0", "0"))
        self.assertEqual(env["FEX_X87REDUCEDPRECISION"], "1")
        self.assertEqual(env["FEX_DYNAMICL1CACHE"], "0")
        self.assertEqual(
            self.wine.runtime_env({"FEX_X87REDUCEDPRECISION": "0"})["FEX_X87REDUCEDPRECISION"],
            "0",
        )

    def test_trace_runtime_staging_paths_and_live_hashes_agree(self):
        app = self.apps[suite.MARK06]
        args = argparse.Namespace(binary=str(self.binary), skip_stage=False, wine_bin=None,
                                  wine_root=None, prefix=None, wine_id=self.wine.id)
        for rel in runner.staged_artifacts(True):
            path = self.wine.path / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(rel.encode())
        with mock.patch.object(runner, "load_manifest", return_value=[self.wine]):
            dry = runner.resolve_trace_runtime(app, args)
        self.assertEqual(dry["wine"]["host_arch"], "arm64")
        self.assertEqual(dry["prefix"], str(bootstrap_prefix.prefix_for(app.name, self.wine)))
        self.assertEqual(set(dry["build_dirs"]), {"unix", "wow64_pe", "wow64_runtime_pe"})
        self.assertEqual(dry["build_dirs"]["unix"], str(runner.ARM64_UNIX_BUILD_DIR))
        self.assertEqual(set(dry["mingw_dirs"]), {"wow64_mingw"})
        hashes = dry["staged_build"]["artifacts"]
        self.assertEqual(len(hashes), 3)
        for rel, row in hashes.items():
            self.assertEqual(row["sha256"], hashlib.sha256(rel.encode()).hexdigest()[:16])
        self.assertEqual(len(runner.staged_artifacts(False)), 5)
        self.assertIn("pe", runner.resolve_build_dirs(args, False))
        with mock.patch.object(runner, "run_command") as stage:
            runner.stage_dxmt9(Path(dry["prefix"]), self.wine.path, runner.resolve_build_dirs(args, True),
                               runner.resolve_mingw_dirs(args, True), arm64=True)
        flags = stage.call_args.args[0]
        self.assertIn("--wow64-only", flags)
        self.assertNotIn("--pe-build-dir", flags)
        self.assertEqual(flags[flags.index("--unix-build-dir") + 1], dry["build_dirs"]["unix"])

    def run_mocked(self, *options, overrides=None):
        prefix = self.root / "prefix"
        prefix.mkdir(exist_ok=True)
        (prefix / "system.reg").touch()
        argv = ["runner", "run", suite.SFIV, "--binary", str(self.binary), "--prefix", str(prefix),
                "--capture-delay-sec", "0", *options]
        seen = {}

        def launch(cmd, **kwargs):
            seen.update(kwargs["env"])
            Image.new("RGB", (12, 12), "green").save(seen["DXMT9_EXPERIMENT_CAPTURE_PATH"])
            kwargs["stdout"].write(b"[sfiv] launch=auto\n[sfiv] args=-nojit\n[sfiv] menu-enter=sent\n"
                                   b"[dxmt9-perf] present_src=1280x800 present_dst=1280x800\n")
            return mock.Mock(returncode=0, **{"poll.return_value": 0})

        with mock.patch.dict(os.environ, overrides or {}, clear=True), mock.patch.object(sys, "argv", argv), \
                mock.patch.object(runner, "DEFAULT_OUTPUT_ROOT", self.root), \
                mock.patch.object(runner, "load_manifest", return_value=[self.wine]), \
                mock.patch.object(runner, "ensure_mac_driver_retina_mode"), \
                mock.patch.object(runner, "stage_dxmt9") as stage, \
                mock.patch.object(runner.subprocess, "Popen", side_effect=launch), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            code = runner.main()
        return code, stage, seen

    def test_launch_stages_once_and_records_requested_msync_with_nojit(self):
        code, stage, env = self.run_mocked()
        self.assertEqual(code, 0)
        stage.assert_called_once()
        self.assertTrue(stage.call_args.kwargs["arm64"])
        self.assertEqual(env["DXMT9_EXPERIMENT_SKIP_STAGE"], "1")
        self.assertIn("d3d9,winemetal_dxmt9=b", env["DXMT9_EXPERIMENT_WINE_DLLOVERRIDES"])
        self.assertIn("d3dx9_41,d3dcompiler_43=n,b", env["DXMT9_EXPERIMENT_WINE_DLLOVERRIDES"])
        self.assertEqual(env["DXMT9_WINEMETAL_SO"], str(self.wine.unix_dir / "winemetal_dxmt9.so"))
        result = json.loads((self.root / suite.SFIV / "result.json").read_text())
        self.assertEqual(result["wine"]["guest_arch"], "x86")
        self.assertEqual(result["launcher_env"]["WINEMSYNC"], "1")
        self.assertEqual(env["FEX_X87REDUCEDPRECISION"], "1")
        self.assertEqual(result["launcher_env"]["FEX_X87REDUCEDPRECISION"], "1")
        self.assertTrue(result["benchmark_conditions"]["nojit_arg"])
        self.assertEqual(result["benchmark_conditions"]["sync_observed"], [])

    def test_fex_dynamic_l1_env_reaches_wine_child_and_is_recorded(self):
        for value in ("0", "1", None):
            overrides = {} if value is None else {"FEX_DYNAMICL1CACHE": value}
            code, _, env = self.run_mocked(overrides=overrides)
            self.assertEqual(code, 0)
            self.assertEqual(env.get("FEX_DYNAMICL1CACHE"), value)
            result = json.loads((self.root / suite.SFIV / "result.json").read_text())
            self.assertEqual(result["launcher_env"]["FEX_DYNAMICL1CACHE"], value)

    def test_fex_suite_request_is_recorded_and_removed_before_wine_child(self):
        cases = (("fixed", "0"), ("adaptive", "1"), ("default", None))
        for requested, value in cases:
            overrides = {"DXMT9_EXPERIMENT_FEX_L1_REQUESTED": requested}
            if value is not None:
                overrides["FEX_DYNAMICL1CACHE"] = value
            code, _, env = self.run_mocked(overrides=overrides)
            self.assertEqual(code, 0)
            self.assertNotIn("DXMT9_EXPERIMENT_FEX_L1_REQUESTED", env)
            result = json.loads((self.root / suite.SFIV / "result.json").read_text())
            self.assertEqual(result["fex_l1_control"]["requested"], requested)
            self.assertEqual(result["fex_l1_control"]["observed_launcher_env_value"], value)
            self.assertFalse(result["fex_l1_control"]["runtime_activation_observed"])

    def test_mismatched_fex_request_fails_before_launch(self):
        code, stage, env = self.run_mocked(
            overrides={"DXMT9_EXPERIMENT_FEX_L1_REQUESTED": "fixed",
                       "FEX_DYNAMICL1CACHE": "1"}
        )
        self.assertEqual(code, 2)
        stage.assert_not_called()
        self.assertEqual(env, {})

    def test_alternate_backend_override_survives_skip_stage(self):
        key = "DXMT9_EXPERIMENT_WINE_DLLOVERRIDES"
        code, stage, env = self.run_mocked(
            "--skip-stage",
            overrides={key: "d3d9=n", "WINEMSYNC": "0", "FEX_X87REDUCEDPRECISION": "0"},
        )
        self.assertEqual(code, 0)
        stage.assert_not_called()
        self.assertEqual(env[key], "d3d9=n")
        self.assertEqual(env["WINEMSYNC"], "0")
        self.assertEqual(env["FEX_X87REDUCEDPRECISION"], "0")
        result = json.loads((self.root / suite.SFIV / "result.json").read_text())
        self.assertEqual(result["launcher_env"]["FEX_X87REDUCEDPRECISION"], "0")

    def test_arm64_skip_stage_without_staged_builtins_preserves_native_override(self):
        code, stage, env = self.run_mocked("--skip-stage")
        self.assertEqual(code, 0)
        stage.assert_not_called()
        overrides = env["DXMT9_EXPERIMENT_WINE_DLLOVERRIDES"]
        self.assertTrue(overrides.startswith("mscoree,mshtml,winemenubuilder.exe=;"))
        self.assertIn("d3d9,winemetal_dxmt9=n,b", overrides)
        self.assertNotIn("d3d9,winemetal_dxmt9=b", overrides)
        self.assertNotIn("DXMT9_WINEMETAL_SO", env)

    def test_arm64_skip_stage_with_staged_builtins_uses_builtin_override(self):
        for rel in runner.staged_artifacts(True):
            path = self.wine.path / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"stub")
        code, stage, env = self.run_mocked("--skip-stage")
        self.assertEqual(code, 0)
        stage.assert_not_called()
        self.assertIn("d3d9,winemetal_dxmt9=b", env["DXMT9_EXPERIMENT_WINE_DLLOVERRIDES"])

    def test_mismatched_guest_or_loader_is_rejected_before_staging(self):
        for case in ("loader", "guest"):
            if case == "guest":
                self.binary.write_bytes(b"not x86")
                args = []
            else:
                args = ["--wine-bin", str(self.root / "other-wine")]
            code, stage, env = self.run_mocked(*args)
            self.assertEqual(code, 2)
            stage.assert_not_called()
            self.assertEqual(env, {})

    def test_prefix_bootstrap_forwards_cow_flags_and_records_metadata(self):
        for extra_args, expect_cow, expect_rebuild_base, method in (
            ((), True, False, "apfs-cow"),
            (("--no-cow-prefix", "--rebuild-base-prefix"), False, True, "wineboot"),
        ):
            with self.subTest(extra_args=extra_args):
                pfx = self.root / f"pfx-{method}"
                base = self.root / "_base"
                boot_res = bootstrap_prefix.BootstrapResult(
                    prefix_path=pfx,
                    wine=self.wine,
                    drive_letter="d",
                    mmap_errors=0,
                    degraded=False,
                    method=method,
                    cloned_from=base if method == "apfs-cow" else None,
                    base_created=method == "apfs-cow",
                )

                def launch(cmd, **kwargs):
                    Image.new("RGB", (12, 12), "green").save(kwargs["env"]["DXMT9_EXPERIMENT_CAPTURE_PATH"])
                    kwargs["stdout"].write(
                        b"[sfiv] launch=auto\n[sfiv] args=-nojit\n[sfiv] menu-enter=sent\n"
                        b"[dxmt9-perf] present_src=1280x800 present_dst=1280x800\n"
                    )
                    return mock.Mock(returncode=0, **{"poll.return_value": 0})

                argv = [
                    "runner", "run", suite.SFIV, "--binary", str(self.binary),
                    "--capture-delay-sec", "0", *extra_args,
                ]
                with mock.patch.dict(os.environ, {}, clear=True), \
                        mock.patch.object(sys, "argv", argv), \
                        mock.patch.object(runner, "DEFAULT_OUTPUT_ROOT", self.root), \
                        mock.patch.object(runner, "load_manifest", return_value=[self.wine]), \
                        mock.patch.object(runner, "prefix_for", return_value=pfx), \
                        mock.patch.object(runner, "bootstrap_prefix", return_value=boot_res) as boot_mock, \
                        mock.patch.object(runner, "stage_dxmt9"), \
                        mock.patch.object(runner.subprocess, "Popen", side_effect=launch), \
                        contextlib.redirect_stdout(io.StringIO()), \
                        contextlib.redirect_stderr(io.StringIO()):
                    code = runner.main()
                self.assertEqual(code, 0)
                boot_mock.assert_called_once()
                self.assertEqual(boot_mock.call_args.kwargs["use_cow"], expect_cow)
                self.assertEqual(boot_mock.call_args.kwargs["rebuild_base"], expect_rebuild_base)
                result = json.loads((self.root / suite.SFIV / "result.json").read_text())
                pb = result["prefix_bootstrap"]
                self.assertTrue(pb["ran"])
                self.assertEqual(pb["method"], method)
                self.assertEqual(pb["cloned_from"], str(base) if method == "apfs-cow" else None)
                self.assertEqual(pb["base_created"], method == "apfs-cow")


class BenchmarkEvidenceTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.log = Path(temp.name) / "dxmt9.log"

    def test_launch_arg_is_required_once_per_process(self):
        for title in ("3dmark05", "3dmark05-direct", "sfiv"):
            for args in ("-nojit", "-nojit -nojit", "-nojit-other", ""):
                self.log.write_text(f"[{title}] args={args}\n")
                app = suite.SFIV if title == "sfiv" else suite.MARK05
                cond = benchmark_conditions(app, self.log, {}, None)
                self.assertEqual(bool(cond["errors"]), args != "-nojit")
        self.assertIsNone(benchmark_conditions("conf-d3d9-triangle", self.log, {}, None))

    def test_cop_requires_observation_and_rejects_mixed_jit_types(self):
        xray_log = self.log.parent / "xray_engine.log"
        xray_log.write_text("".join(f"compiling shader {name}\n" for name in COP_REQUIRED_SHADERS))
        for types, valid in (([], False), (["nil", "nil"], True), (["nil", "table"], False)):
            self.log.write_text("[stkcop] args=-max-threads 2 -nojit\n" + "".join(
                f"[stkcop] profiler hook skipped, jit={kind}, debug=nil\n" for kind in types))
            cond = benchmark_conditions(suite.COP, self.log, {}, None)
            self.assertEqual(len(cond["lua_hooks"]), len(types))
            self.assertEqual(cond["missing_required_shaders"], [])
            self.assertEqual(not cond["errors"], valid)

    def test_cop_requires_mandatory_shaders_in_xray_engine_log(self):
        self.log.write_text(
            "[stkcop] args=-max-threads 2 -nojit\n"
            "[stkcop] profiler hook skipped, jit=nil, debug=nil\n"
        )
        xray_log = self.log.parent / "xray_engine.log"
        # Missing xray_engine.log fails closed.
        missing_log = benchmark_conditions(suite.COP, self.log, {}, None)
        self.assertEqual(missing_log["missing_required_shaders"], list(COP_REQUIRED_SHADERS))
        self.assertTrue(any("xray_engine.log" in err for err in missing_log["errors"]))
        # Dropping any single mandatory shader (e.g. xrRender_R2 LuaJIT corruption) fails.
        for omitted in COP_REQUIRED_SHADERS:
            xray_log.write_text(
                "".join(f"compiling shader {name}\n" for name in COP_REQUIRED_SHADERS if name != omitted)
            )
            cond = benchmark_conditions(suite.COP, self.log, {}, None)
            self.assertEqual(cond["missing_required_shaders"], [omitted])
            self.assertTrue(any(omitted in err for err in cond["errors"]))
        # All mandatory shaders present passes cleanly.
        xray_log.write_text("".join(f"compiling shader {name}\n" for name in COP_REQUIRED_SHADERS))
        ok = benchmark_conditions(suite.COP, self.log, {}, None)
        self.assertEqual(ok["compiled_shader_count"], len(COP_REQUIRED_SHADERS))
        self.assertEqual(ok["missing_required_shaders"], [])
        self.assertEqual(ok["errors"], [])

    def test_05_error_dialog_and_zero_exit_are_not_a_benchmark(self):
        self.log.write_text("[3dmark05] args=-gt1 -nojit scene.3dr\n")
        for override in ("d3d9,winemetal_dxmt9=b", "d3d9,winemetal_dxmt9=n,b"):
            with self.subTest(override=override):
                env = {"DXMT9_EXPERIMENT_WINE_HOST_ARCH": "arm64",
                       "DXMT9_EXPERIMENT_WINE_DLLOVERRIDES": override}
                self.assertTrue(benchmark_conditions(suite.MARK05, self.log, env, {"missing_requested": True})["errors"])
                self.assertFalse(benchmark_conditions(suite.MARK05, self.log, env, {"missing_requested": False})["errors"])
        dxvk_env = {"DXMT9_EXPERIMENT_WINE_HOST_ARCH": "arm64",
                    "DXMT9_EXPERIMENT_WINE_DLLOVERRIDES": "d3d9=n"}
        self.assertFalse(benchmark_conditions(suite.MARK05, self.log, dxvk_env, {"missing_requested": True})["errors"])

    def test_autorun_timeout_without_display_start_or_save_fails(self):
        env = {"DXMT9_3DMARK06_AUTORUN": "1"}
        artifacts = {"requested": {"value": r"C:\gt1.3dr"}, "missing_requested": False}
        records = ["[3dmark06] args=-gt1 -nojit",
                   "[3dmark06-resolution] source=visible-main-window requested=1280x800 observed=1280x800 status=pass",
                   "[3dmark06-autorun] benchmark started (main window disabled)",
                   "[3dmark06-result] status=saved file=gt1.3dr bytes=123"]
        for omitted in range(len(records) + 1):
            self.log.write_text("\n".join(v for i, v in enumerate(records) if i != omitted))
            cond = benchmark_conditions(suite.MARK06, self.log, env, artifacts)
            self.assertEqual(bool(cond["errors"]), omitted < len(records))
        artifacts["missing_requested"] = True
        self.assertTrue(benchmark_conditions(suite.MARK06, self.log, env, artifacts)["errors"])
        self.assertFalse(benchmark_conditions(suite.MARK06, self.log, {}, artifacts)["errors"])

    def test_renderer_mismatch_and_native_teardown_exception(self):
        self.log.write_text("[sfiv] args=-nojit\npresent_src=1280x720 present_dst=1280x800\n"
                            "msync: up and running.\nlibc++abi: terminating due to uncaught exception\n")
        cond = benchmark_conditions(suite.SFIV, self.log, {}, None)
        self.assertEqual(cond["sync_observed"], ["msync"])
        self.assertIn("present_src", cond["errors"][0])
        self.assertTrue(runner.scan_log_for_failures(self.log))


class SuiteTests(unittest.TestCase):
    def test_new_tag_can_continue_without_replaying_earlier_scenes(self):
        args = ["suite", "--tag", "continuation", "--start-at", "06-gt1"]
        with mock.patch.object(sys, "argv", args), contextlib.redirect_stdout(io.StringIO()) as output:
            self.assertEqual(suite.main(), 0)
        self.assertEqual([row["scene"] for row in json.loads(output.getvalue())],
                         [s.name for s in suite.SCENES[3:]])
        with mock.patch.object(sys, "argv", args + ["--run"]), \
                mock.patch.object(suite, "preflight", return_value={}) as check, \
                mock.patch.object(suite, "run_suite", return_value=0) as run:
            self.assertEqual(suite.main(), 0)
        check.assert_called_once_with("continuation", suite.SCENES[3:], "fixed")
        run.assert_called_once_with("continuation", {}, None, suite.SCENES[3:])

    def test_check_samples_sensors_once_without_waiting_or_launching(self):
        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.object(suite, "preflight", return_value={}), \
                mock.patch.object(suite, "run_suite") as run, \
                mock.patch.object(suite.time, "sleep") as wait, \
                contextlib.redirect_stdout(io.StringIO()) as output:
            helper = Path(tmp) / "sensors"
            helper.write_text("""#!/bin/sh
echo '{"thermal_state":1, "CPU Sensor":67.5, "GPU Sensor":34}'
""")
            helper.chmod(0o755)
            with mock.patch.object(sys, "argv", ["suite", "--check", "--sensors", str(helper)]):
                self.assertEqual(suite.main(), 0)
            self.assertEqual(json.loads(output.getvalue())["sensors"],
                             {"thermal_state": 1, "peak_celsius": 67.5})
            run.assert_not_called()
            wait.assert_not_called()

    def test_bad_sensor_inputs_fail_before_start(self):
        for readings in ([], {}, {"thermal_state": 0}, {"thermal_state": 4, "Sensor": 38},
                         {"thermal_state": 0, "Sensor": "failed"}, {"thermal_state": 0, "Sensor": 0}):
            with mock.patch.object(suite.subprocess, "check_output", return_value=json.dumps(readings)), \
                    self.assertRaises(ValueError):
                suite.wait_for_cooldown(Path("sensors"))

    def test_target_run_uses_only_selected_scenes_once_in_suite_order(self):
        requested = ["--scene", "sfiv", "--scene", "06-gt2"]
        with mock.patch.object(sys, "argv", ["suite", "--dry-run", *requested]), \
                contextlib.redirect_stdout(io.StringIO()) as output:
            self.assertEqual(suite.main(), 0)
        self.assertEqual([row["scene"] for row in json.loads(output.getvalue())], ["06-gt2", "sfiv"])
        with mock.patch.object(sys, "argv", ["suite", "--run", *requested]), \
                mock.patch.object(suite, "preflight", return_value={}) as check, \
                mock.patch.object(suite, "run_suite", return_value=0) as run:
            self.assertEqual(suite.main(), 0)
        self.assertEqual([s.name for s in check.call_args.args[1]], ["06-gt2", "sfiv"])
        self.assertEqual(run.call_args.args[3], check.call_args.args[1])
        for extra in (["--scene", "sfiv"], ["--start-at", "05-gt1"], ["--scene", "bad"]):
            with mock.patch.object(sys, "argv", ["suite", "--run", *requested, *extra]), \
                    contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as failure:
                suite.main()
            self.assertEqual(failure.exception.code, 2)

    def test_default_dry_run_plans_each_scene_once_without_local_payloads(self):
        buf = io.StringIO()
        with mock.patch.object(suite, "preflight") as inputs, \
                mock.patch.object(suite, "run_suite") as run, \
                mock.patch.object(sys, "argv", ["suite", "--tag", "test"]), \
                contextlib.redirect_stdout(buf):
            self.assertEqual(suite.main(), 0)
        inputs.assert_not_called()
        run.assert_not_called()
        plan = json.loads(buf.getvalue())
        self.assertEqual(len(plan), 14)
        self.assertEqual(len({p["output"] for p in plan}), 14)
        self.assertEqual([p["scene"] for p in plan], [
            "05-gt1", "05-gt2", "05-gt3", "06-gt1", "06-gt2", "06-hdr1", "06-hdr2",
            "sfiv", "cop-day", "cop-night", "cop-rain", "cop-sunshafts", "tlr", "heaven",
        ])
        for point in plan:
            cmd, env = point["cmd"], point["env"]
            self.assertEqual(cmd[cmd.index("--wine-id") + 1], "hadron-0.4.1")
            self.assertEqual(point["launcher_flag"], "-nojit")
            self.assertEqual(point["fex_l1_control"]["requested"], "fixed")
            self.assertEqual(point["fex_l1_control"]["effective_launch_env_value"], "0")
            self.assertEqual(env["FEX_DYNAMICL1CACHE"], "0")
            self.assertEqual(env["WINEESYNC"], "0")
            self.assertEqual(env["WINEMSYNC"], "1" if point["scene"] == "sfiv" else "0")
            if cmd[3] in (suite.SFIV, suite.MARK06):
                self.assertEqual(point["resolution"], "1280x800")
            if cmd[3] == suite.MARK06:
                self.assertEqual(env["DXMT9_3DMARK06_RESULT_FILE"], rf"C:\test-{point['scene']}.3dr")
                self.assertEqual(env["DXMT9_CONFIG"], "d3d9.forceAspectRatio=16:10")
            elif cmd[3] == suite.COP:
                self.assertEqual(env["DXMT9_STKCOP_VID_MODE"], "1280x720")
                self.assertEqual(env["DXMT9_STKCOP_SND_TARGETS"], "32")
            elif cmd[3] == suite.TLR:
                self.assertEqual(point["resolution"], "1280x720")
                self.assertEqual(env["DXMT9_TLR_LAUNCH"], "auto")
                self.assertEqual((env["DXMT9_TLR_RES_X"], env["DXMT9_TLR_RES_Y"]), ("1280", "720"))
                self.assertEqual(env["DXMT9_DISABLE_VSYNC"], "1")
                self.assertEqual(env["DXMT9_PERF_FRAME_SAMPLING"], "1")
            elif cmd[3] == suite.HEAVEN:
                self.assertEqual(point["resolution"], "1280x720")
                self.assertEqual(env["DXMT9_HEAVEN_LAUNCH"], "auto")
                self.assertEqual(env["DXMT9_HEAVEN_QUALITY"], "high")
                self.assertEqual((env["DXMT9_HEAVEN_RES_X"], env["DXMT9_HEAVEN_RES_Y"]), ("1280", "720"))
                self.assertEqual(env["DXMT9_DISABLE_VSYNC"], "1")
                self.assertEqual(env["DXMT9_PERF_FRAME_SAMPLING"], "1")

    def test_suite_ignores_inherited_loader_scene_and_logging_overrides(self):
        old = {"DXMT9_3DMARK05_ARGS": "-cpuall", "DXMT9_3DMARK06_DRY_RUN": "1",
               "WINEPREFIX": "other", "FEX_SMCCHECKS": "full",
               "FEX_DYNAMICL1CACHE": "1", "DYLD_LIBRARY_PATH": "/old"}
        with mock.patch.dict(os.environ, old):
            env = suite.launch_environment(suite.SCENES[0].plan("test")["env"])
            default_env = suite.launch_environment(
                suite.SCENES[0].plan("test", "default")["env"]
            )
        self.assertTrue(set(old).difference({"FEX_DYNAMICL1CACHE"}).isdisjoint(env))
        self.assertEqual(env["FEX_DYNAMICL1CACHE"], "0")
        self.assertNotIn("FEX_DYNAMICL1CACHE", default_env)
        self.assertEqual(env["DXMT9_3DMARK05_LANE"], "gt1")

    def test_fex_l1_plan_maps_choices_and_rejects_other_runtimes(self):
        fixed = suite.fex_l1_control("fixed")
        adaptive = suite.fex_l1_control("adaptive")
        default = suite.fex_l1_control("default")
        self.assertEqual(fixed["effective_launch_env_value"], "0")
        self.assertEqual(adaptive["effective_launch_env_value"], "1")
        self.assertIsNone(default["effective_launch_env_value"])
        self.assertFalse(fixed["runtime_activation_observed"])
        with self.assertRaises(ValueError):
            suite.fex_l1_control("fixed", runtime_id="sikarugir-cx-24.0.7")

    def test_qualified_fex_control_requires_the_observed_child_environment(self):
        fixed = suite.fex_l1_control("fixed")
        self.assertEqual(
            suite.observe_fex_l1_delivery(fixed, {"FEX_DYNAMICL1CACHE": "0"})[
                "observed_launcher_env_value"
            ],
            "0",
        )
        default = suite.fex_l1_control("default")
        self.assertIsNone(
            suite.observe_fex_l1_delivery(default, {"FEX_DYNAMICL1CACHE": None})[
                "observed_launcher_env_value"
            ]
        )
        for environment in ({}, {"FEX_DYNAMICL1CACHE": "1"}):
            with self.assertRaisesRegex(ValueError, "environment mismatch"):
                suite.observe_fex_l1_delivery(fixed, environment)

    def test_fex_older_results_are_readable_and_new_null_values_are_explicit(self):
        self.assertEqual(suite.qualified_fex_metadata({}, {"launcher_env": {}}), {})
        for request in ("fixed", "adaptive", "default"):
            plan = suite.fex_l1_control(request)
            ready = {"fex_l1_control": plan}
            env = {"FEX_DYNAMICL1CACHE": plan["effective_launch_env_value"]}
            delivered = suite.observe_fex_l1_delivery(plan, env)
            result = {"launcher_env": env, "fex_l1_control": delivered}
            self.assertEqual(suite.qualified_fex_metadata(ready, result), {"fex_l1_control": delivered})
            with self.assertRaisesRegex(ValueError, "missing FEX"):
                suite.qualified_fex_metadata({}, result)
            with self.assertRaisesRegex(ValueError, "environment mismatch"):
                suite.qualified_fex_metadata(ready, result | {"launcher_env": {}})
            for key in ("observed_launcher_env_value", "effective_launch_env_value", "requested"):
                missing = delivered.copy()
                del missing[key]
                with self.assertRaisesRegex(ValueError, "mismatched FEX"):
                    suite.qualified_fex_metadata(ready, result | {"fex_l1_control": missing})

    def test_hadron_fex_modules_expose_the_env_config(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for relative in ("lib/wine/aarch64-windows/libwow64fex.dll",
                             "lib/wine/aarch64-windows/xtajit.dll"):
                path = root / relative
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"FEX_DYNAMICL1CACHE\0DynamicL1Cache")
            suite.verify_fex_l1_configuration(root)
            (root / "lib/wine/aarch64-windows/xtajit.dll").write_bytes(b"no config")
            with self.assertRaisesRegex(ValueError, "does not expose"):
                suite.verify_fex_l1_configuration(root)

    def test_cli_dry_run_records_requested_control(self):
        for request, expected in (("fixed", "0"), ("adaptive", "1"), ("default", None)):
            with mock.patch.object(sys, "argv", ["suite", "--fex-l1", request]), \
                    contextlib.redirect_stdout(io.StringIO()) as output:
                self.assertEqual(suite.main(), 0)
            plans = json.loads(output.getvalue())
            self.assertEqual(plans[0]["fex_l1_control"]["requested"], request)
            self.assertEqual(plans[0]["fex_l1_control"]["effective_launch_env_value"], expected)
            self.assertEqual("FEX_DYNAMICL1CACHE" in plans[0]["env"], expected is not None)

    def test_suite_never_retries_a_failed_scene_and_refuses_reused_tag(self):
        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.object(runner, "DEFAULT_OUTPUT_ROOT", Path(tmp)), \
                mock.patch.object(suite.subprocess, "check_output", return_value=b"unlocked"), \
                mock.patch.object(suite.time, "sleep"), \
                mock.patch.object(suite.subprocess, "run", return_value=mock.Mock(returncode=1)) as invoke, \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(suite.run_suite("fresh", {}, None), 1)
            self.assertEqual(invoke.call_count, len(suite.SCENES))
            self.assertEqual(len({c.args[0][-1] for c in invoke.call_args_list}), len(suite.SCENES))
            with self.assertRaises(FileExistsError):
                suite.run_suite("fresh", {}, None)
            self.assertEqual(invoke.call_count, len(suite.SCENES))

    def test_validate_single_official_3dr_score_and_display(self):
        def field(label, value):
            return f"<{label}><EnumValue><Formatted>{value}</Formatted></EnumValue></{label}>"

        def setting(name, value):
            return (f'<Setting>{field("Name", name)}<Values><EnumValue><Plain>{value}</Plain>'
                    '</EnumValue></Values></Setting>')

        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "gt1.3dr"
            scene = suite.SCENES[3]
            row = ('<Result>' + field("Name", "GT1 - Return To Proxycon") +
                   '<ResultValue unit="FPS">17.5</ResultValue>'
                   '<Status><EnumValue><Plain>0</Plain></EnumValue></Status></Result>')
            for height, scores, valid in ((800, row, True), (720, row, False),
                                          (800, row.replace("GT1", "GT2"), False),
                                          (800, row * 2, False), (800, "", False),
                                          (800, row.replace(">0<", ">1<"), False)):
                xml = f'<Benchmark>{setting("Width", 1280)}{setting("Height", height)}{scores}</Benchmark>'
                with zipfile.ZipFile(path, "w") as archive:
                    archive.writestr("Result.xml", xml.encode("utf-16"))
                if valid:
                    self.assertEqual(suite.mark_result(scene, path)["fps"], 17.5)
                else:
                    with self.assertRaises(ValueError):
                        suite.mark_result(scene, path)

    def test_cop_uses_general_and_requires_frames(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "daybenchmark.result"
            data = "[general]\nmin=10\naverage=65\nmax=110\n[per_frame_stats]\n"
            path.write_text(data)
            with self.assertRaises(ValueError):
                suite.cop_result(path)
            path.write_text(data + "000=70.1\n")
            self.assertEqual(suite.cop_result(path)["fps"], 65.0)

    def test_sfiv_renderer_samples_are_distinct_from_score(self):
        result = suite.sfiv_samples("[dxmt9-perf-frame frame=0 wall_ms=0]\n"
                                    "[dxmt9-perf-frame frame=1 wall_ms=10]\n"
                                    "[dxmt9-perf-frame frame=2 wall_ms=30]")
        self.assertEqual((result["samples"], result["wall_ms"], result["sampled_fps"]), (2, 40, 50))
        self.assertNotIn("fps", result)
        with self.assertRaises(ValueError):
            suite.sfiv_samples("[dxmt9-perf-frame frame=0 wall_ms=0]")

    def test_tlr_conditions_and_post_start_samples(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "dxmt9.log"
            log.write_text(
                "[tlr] launch=auto resolution=1280x720\n"
                "[tlr] args=-nojit -WINDOWED ResX=1280 ResY=720\n"
                "[tlr] eula=accepted\n"
                "[dxmt9-perf-frame frame=1 wall_ms=5]\n"
                "[tlr] menu-start=sent xy=150,350\n"
                "[dxmt9-perf] present_src=1280x720 present_dst=1280x720\n"
                "[dxmt9-perf-frame frame=2 wall_ms=10]\n"
                "[dxmt9-perf-frame frame=3 wall_ms=15]\n"
            )
            cond = benchmark_conditions(suite.TLR, log, {}, None)
            self.assertEqual(cond["errors"], [])
            self.assertTrue(cond["eula_accepted"] and cond["menu_started"])
            result = suite.tlr_samples(log.read_text())
            self.assertEqual((result["samples"], result["wall_ms"], result["sampled_fps"]), (2, 25, 80))
            self.assertNotIn("fps", result)

            log.write_text(
                "[tlr] launch=auto resolution=1280x720\n"
                "[tlr] args=-nojit -WINDOWED ResX=1280 ResY=720\n"
                "[dxmt9-perf] present_src=1024x768 present_dst=1280x720\n"
            )
            bad = benchmark_conditions(suite.TLR, log, {}, None)
            self.assertTrue(any("menu-start=sent" in err for err in bad["errors"]))
            self.assertTrue(any("present_src" in err for err in bad["errors"]))

    def test_heaven_conditions_and_post_load_samples(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "dxmt9.log"
            hlog = Path(tmp) / "heaven_log.html"
            log.write_text(
                "[heaven] launch=auto quality=high resolution=1280x720\n"
                "[heaven] args=-nojit -project_name Heaven -video_app direct3d9\n"
                "[dxmt9-perf-frame frame=1 wall_ms=500]\n"
                "[heaven] phoronix=running\n"
                "[dxmt9-perf] present_src=1280x720 present_dst=1280x720\n"
                "[dxmt9-perf-frame frame=2 wall_ms=25]\n"
                "[dxmt9-perf-frame frame=3 wall_ms=25]\n"
            )
            hlog.write_text("<div>FPS: 34.5</div><div>Score: 869</div>")
            cond = benchmark_conditions(suite.HEAVEN, log, {}, None)
            self.assertEqual(cond["errors"], [])
            self.assertTrue(cond["phoronix_running"])
            self.assertEqual(cond["quality"], "high")
            result = suite.heaven_samples(log.read_text(), hlog)
            self.assertEqual((result["samples"], result["wall_ms"], result["sampled_fps"]), (2, 50, 40))
            self.assertEqual((result["official_fps"], result["official_score"]), (34.5, 869.0))

            log.write_text(
                "[heaven] launch=auto quality=high resolution=1280x720\n"
                "[heaven] args=-nojit -project_name Heaven -video_app direct3d9\n"
                "[dxmt9-perf] present_src=800x600 present_dst=1280x720\n"
            )
            bad = benchmark_conditions(suite.HEAVEN, log, {}, None)
            self.assertTrue(any("phoronix=running" in err for err in bad["errors"]))
            self.assertTrue(any("present_src" in err for err in bad["errors"]))


if __name__ == "__main__":
    unittest.main()
