#!/usr/bin/env python3
"""Default model and monitor checks plus opt-in native schedule tests."""
import ctypes as ct
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/verification/seeds"))
sys.path.insert(0, str(ROOT / "tests/verification/hunt"))
import benchmark_workloads as benchmarks
import cop_workloads as cop
import family_monitors
import hunt_temporal as hunt
import lean_oracle_client as lean_oracle
import query_monitor as query
import query_profile as profile
import queued_pass_cost as queued
import workload_provenance as provenance
import workload_shape as shape

NATIVE = sys.argv[1:2] == ["--native"]
if NATIVE:
    paths = dict(zip(dict.fromkeys(hunt.ADAPTERS.values()), sys.argv[2:], strict=True))
    RUN = {key: hunt.adapter(ct.CDLL(str(Path(paths[driver]).resolve())), key)
           for key, driver in hunt.ADAPTERS.items()}
    del sys.argv[1:]


def reference(actions, grouped=True, control=0):
    return list(query.reference(actions, grouped))


class QueuedPassTests(unittest.TestCase):
    def test_cut_and_attachment_identity(self):
        self.assertEqual(queued.encode("pass", ["Draw+cut", "Back"]), "DB 1\n")
        self.assertEqual(queued.encode("pass", ["Back", "Draw", "Offscreen", "Draw+cut", "Back"]),
                         "BDODB 8\n")
        self.assertEqual(queued.encode("3dmark06", ["SwitchDS", "ColorDepth+cut", "Color"]),
                         "SZC 2\n")
        for trace in ([], ["Draw"] * 9, ["Draw+cut+cut"], ["Color"]):
            with self.assertRaises(ValueError):
                queued.encode("pass", trace)

    def test_count_limits_and_carry_parity(self):
        trace = ["Draw+cut", "Back"]
        values = ["2 2 1 1"] * len(queued.LANES)
        for lane in ("closed", "queued", "late"):
            values[queued.LANES.index(lane)] = "3 3 2 2"
        row = queued.decode(" ".join(values), 14, trace)
        self.assertEqual(row["queued"]["depth_stores"], 2)
        for value in ("3 3 2 2", "2 2 3 2", "2 2 -1 1", "2 2"):
            values[queued.LANES.index("carry")] = value
            with self.assertRaisesRegex(ValueError, "case 14"):
                queued.decode(" ".join(values), 14, trace)

    def test_store_budget_separates_forced_and_unseen_clear(self):
        trace = ["Draw+cut", "Back+cut"]
        values = dict.fromkeys(queued.LANES, "2 2 1 1")
        values.update(closed="3 3 3 3", queued="3 3 2 2", late="3 3 2 2")
        queued.decode(" ".join(values.values()), 0, trace)
        # All counts are plausible. Only a per-aspect model catches the
        # old missed discard on a scheduled close before a known full clear.
        values["middle"] = "2 2 2 2"
        with self.assertRaisesRegex(ValueError, "middle depth_stores.*case 0"):
            queued.decode(" ".join(values.values()), 0, trace)
        values["middle"] = "2 2 1 1"
        values["closed"] = "3 3 1 2"
        with self.assertRaisesRegex(ValueError, "closed depth_stores"):
            queued.decode(" ".join(values.values()), 0, trace)

    def test_budget_tracks_attachment_identity_and_untouched_aspects(self):
        for trace, expected in [
            (["Offscreen"], "2 2 1 1"),
            (["SwitchDS", "ColorDepth"], "3 2 2 3"),
            (["Offscreen", "Back", "Offscreen"], "4 3 1 1"),
            (["Rect", "Back"], "3 3 2 2"),
            (["Draw", "ColorDepth", "Color"], "3 1 2 3"),
        ]:
            line = (expected + " ") * len(queued.LANES)
            queued.decode(line, 21, trace)
            # A common regression in all lanes also defeats a pairwise check.
            with self.assertRaisesRegex(ValueError, "whole .*case 21"):
                queued.decode("2 1 1 1 " * len(queued.LANES), 21, trace)

    def test_replay_binds_every_input(self):
        report = dict(target="pass", inputs=[dict(trace=["Draw+cut", "Back"])])
        line = " ".join("3 3 2 2" if lane in ("closed", "queued", "late") else "2 2 1 1"
                        for lane in queued.LANES)
        with patch.object(queued.subprocess, "run",
                          return_value=subprocess.CompletedProcess([], 0, line, "")):
            queued.record(Path(__file__), report)
            queued.replay(Path(__file__), report)
            for key in ("queued_cost", "queued_encoder_sha256"):
                partial = report.copy()
                del partial[key]
                with self.assertRaisesRegex(ValueError, "incomplete queued encoder"):
                    queued.replay(Path(__file__), partial)
            report["inputs"][0]["trace"] = ["Draw+cut", "Back", "Draw"]
            with self.assertRaisesRegex(ValueError, "replay mismatch"):
                queued.replay(Path(__file__), report)

    def test_incomplete_capture_never_reports_pass(self):
        report = dict(status="passed", target="pass", inputs=[dict(trace=["Draw"])])
        with tempfile.TemporaryDirectory() as folder:
            with self.assertRaises(FileNotFoundError):
                queued.record(Path(folder) / "missing", report)
        self.assertEqual(report["status"], "incomplete")
        report["status"] = "passed"
        with patch.object(queued.subprocess, "run",
                          return_value=subprocess.CompletedProcess([], 2, "", "failed load")):
            with self.assertRaisesRegex(ValueError, "case 0.*failed load"):
                queued.record(Path(__file__), report)
        self.assertEqual(report["status"], "incomplete")


class MonitorTests(unittest.TestCase):
    def test_registry_and_mutation_configs(self):
        self.assertEqual(len(hunt.audit()), 7)
        self.assertEqual(set(query.CONTROLS), set(hunt.FIXTURES))

    def test_published_does_not_mean_covered(self):
        actions = query.PREFIX + ["Draw", "Flush", "Flush", "Submit", "Complete", "Read"]
        rows = reference(actions)
        self.assertEqual([r["requests"] for r in rows[3:6]], [1, 2, 2])
        self.assertEqual([r["covered"] for r in rows[3:6]], [0, 1, 1])
        self.assertEqual([r["observed"] for r in rows[-3:]], [0, 0, 1])
        rows[3]["covered"] = 1
        with self.assertRaisesRegex(query.Violation, "IndividualFlushCoverage at action 3"):
            query.monitor(actions, rows, True)

    def test_progress_requires_witness(self):
        prefix = ["End", "Flush"]
        for tail in ([], ["Poll"] * 12, ["Stutter"]):
            actions = prefix + tail
            result = query.monitor(actions, reference(actions), True)
            self.assertEqual(result, dict(outstanding=1, cancelled=0))
        for tail in (["Reset"], ["End"], ["Reset", "End", "Submit", "Complete", "Read"]):
            actions = prefix + tail
            result = query.monitor(actions, reference(actions), True)
            self.assertEqual(result, dict(outstanding=0, cancelled=1))
            self.assertEqual(reference(actions)[-1]["observed"], 0)
        actions = prefix + ["Stutter"]
        rows = reference(actions)
        for row in rows[1:]:
            row["requested"] = 0
        with self.assertRaisesRegex(query.Violation, "FlushProgress"):
            query.monitor(actions, rows, True, progress_only=True)
        with self.assertRaisesRegex(ValueError, "incomplete event"):
            query.monitor(actions, rows[:-1], True)

    def test_tlc_rejects_wrong_property_and_incomplete_trace(self):
        with self.assertRaisesRegex(ValueError, "wrong TLC"):
            query.project_tlc("Error: Invariant NoEarlyResult is violated.", "CoverageSound")
        with self.assertRaisesRegex(ValueError, "incomplete"):
            query.project_tlc("Error: Temporal property FlushProgress was violated.", "FlushProgress")
        text = 'Error: Invariant NoEarlyResult is violated.\n'
        for i, (phase, covered) in enumerate([("Idle", "FALSE"), ("Open", "FALSE"),
                                              ("Requested", "TRUE"), ("Success", "TRUE")], 1):
            text += (f'State {i}: <Next>\nphase |-> "{phase}", covered |-> {covered}, '
                     f'polled |-> {covered}, gpuReady |-> FALSE\n')
        self.assertEqual(query.project_tlc(text, "NoEarlyResult")[0], ["End", "Flush", "Poll"])
        with self.assertRaisesRegex(ValueError, "missing TLC state"):
            query.project_tlc(text.replace("State 2:", "State 9:"), "NoEarlyResult")

    def test_feedback_reduction_and_replay(self):
        report = {}
        with self.assertRaises(ValueError):
            hunt.search("query", reference, 9, 0, report)
        hunt.search("query", reference, 9, 64, report)
        self.assertEqual({row["objective"] for row in report["inputs"] if row["parent"] is not None},
                         set(query.METRICS))
        self.assertTrue(any(len(item["trace"]) > len(item["reduced"]["trace"])
                            for item in report["winners"].values()))
        hunt.replay("query", reference, json.loads(json.dumps(report)))
        report["winners"]["repeat_requests"]["reduced"]["trace"].append("Poll")
        with self.assertRaises(ValueError):
            hunt.replay("query", reference, report)

    def test_violation_precedes_scoring(self):
        def broken(actions, grouped):
            rows = reference(actions, grouped)
            rows[2]["observed"] = 1
            return rows
        report = {}
        with self.assertRaisesRegex(query.Violation, "NoEarlyResult"):
            hunt.search("query", broken, 123, 20, report)
        self.assertNotIn("winners", report)
        self.assertEqual(report["failure"]["first"], report["failure"]["replay"])
        self.assertLess(len(report["failure"]["reduced"]["trace"]), len(report["failure"]["trace"]))
        with self.assertRaisesRegex(query.Violation, "NoEarlyResult"):
            hunt.replay("query", broken, report)
        with self.assertRaisesRegex(ValueError, "did not reproduce"):
            hunt.replay("query", reference, report)


COP_PROFILE = ROOT / "tests/verification/seeds/profiles/cop-day.json"


def cop_profile(target):
    return json.loads(COP_PROFILE.with_name(f"cop-{target}.json").read_text())


def benchmark_profile(target):
    return json.loads(COP_PROFILE.with_name(provenance.FILES[target]).read_text())


class ProvenanceTests(unittest.TestCase):
    def test_benchmark_evidence_and_drift(self):
        assets = ROOT / provenance.ASSETS
        data = provenance.audit_benchmarks(assets)
        for target, row in data["profiles"].items():
            report = {}
            provenance.load_profile(assets / row["file"], target, report)
            ref = report["workload_provenance"]
            self.assertEqual(ref["manifest_sha256"], profile.sha(assets / provenance.BENCHMARKS))
            self.assertEqual(ref["file_sha256"], row["sha256"])
            self.assertEqual(row["module"]["sha256"], benchmark_profile(target)["module_sha256"])
        with self.assertRaisesRegex(ValueError, "wrong bundled"):
            provenance.load_profile(assets / "sfiv.json", "3dmark05", {})
        with tempfile.TemporaryDirectory() as scratch:
            local = Path(scratch)
            for target in benchmarks.SOURCES:
                shutil.copyfile(assets / provenance.FILES[target], local / provenance.FILES[target])
            manifest = local / provenance.BENCHMARKS
            raw = (assets / provenance.BENCHMARKS).read_bytes()
            for field, value in (("operation", "procedure_pseudo_code"), ("length", 37),
                                 ("raw_result", "fixture"), ("rva", "0x0"), ("archive_sha256", "bad")):
                changed = json.loads(raw)
                changed["profiles"]["3dmark05"]["procedures"]["stream_source"][field] = value
                manifest.write_text(json.dumps(changed))
                with self.assertRaises(ValueError):
                    provenance.audit_benchmarks(local)
            manifest.write_bytes(raw)
            custom = local / "sfiv.json"
            custom.write_bytes(custom.read_bytes() + b" ")
            with self.assertRaisesRegex(ValueError, "workload drift"):
                provenance.audit_benchmarks(local)
            report = {}
            provenance.load_profile(custom, "sfiv", report)
            self.assertNotIn("workload_provenance", report)

    def test_portable_manifest_and_campaign_reference(self):
        assets = ROOT / provenance.ASSETS
        data = provenance.audit(assets)
        if (ROOT / ".git").exists():
            provenance.check_index(ROOT)
        for target, row in data["profiles"].items():
            report = {}
            path = assets / row["file"]
            self.assertEqual(provenance.load_profile(path, target, report), json.loads(path.read_text()))
            ref = report["workload_provenance"]
            self.assertEqual(ref["manifest_sha256"], profile.sha(assets / provenance.MANIFEST))
            self.assertEqual(ref["file_sha256"], profile.sha(path))
        with self.assertRaisesRegex(ValueError, "wrong bundled"):
            provenance.load_profile(COP_PROFILE, "stream", {})


class LeanOracleClientTests(unittest.TestCase):
    def test_verify_all_targets_against_lean_oracles(self):
        for target in lean_oracle.TARGET_ORACLE:
            with self.subTest(target=target):
                client = lean_oracle.LeanOracleClient(lean_oracle.TARGET_ORACLE[target])
                if not client.available:
                    res = lean_oracle.verify_target_schedule(target, [], strict=False)
                    self.assertFalse(res["leanVerified"])
                    self.assertEqual(res["status"], "unavailable")
                else:
                    res = lean_oracle.verify_target_schedule(target, [], strict=True)
                    self.assertTrue(res["leanVerified"])
                    self.assertEqual(res["status"], "verified")
                    self.assertGreater(res["stepsChecked"], 0)
                    report = {"winners": {"m": {"reduced": {"trace": []}}}}
                    stamped = hunt.verify_lean_report(target, report, strict=True)
                    self.assertTrue(report["leanVerified"])
                    self.assertEqual(report["leanOracle"], stamped)

    def test_manifest_rejects_drift_or_unreviewed_content(self):
        with tempfile.TemporaryDirectory() as scratch:
            assets = Path(scratch)
            for name in [provenance.MANIFEST, *provenance.FILES.values()]:
                shutil.copyfile(ROOT / provenance.ASSETS / name, assets / name)
            manifest = assets / provenance.MANIFEST
            original = manifest.read_bytes()
            for field, value in (("rva", "0x0"), ("archive_sha256", "bad"),
                                 ("evidence_id", "ev_" + "f" * 64), ("pseudocode", "fixture")):
                doc = json.loads(original)
                doc["profiles"]["pass"]["procedures"]["bind"][field] = value
                manifest.write_text(json.dumps(doc))
                with self.assertRaises(ValueError):
                    provenance.audit(assets)
            manifest.write_bytes(original)
            local = assets / COP_PROFILE.name
            data = json.loads(local.read_text())
            data["weights"][0] -= 1
            local.write_text(json.dumps(data))
            with self.assertRaisesRegex(ValueError, "workload drift"):
                provenance.audit(assets)
            report = {}
            provenance.load_profile(local, "query", report)
            self.assertNotIn("workload_provenance", report)
            with self.assertRaisesRegex(ValueError, "duplicate"):
                provenance.load('{"file":"a", "file":"b"}')

    @unittest.skipUnless(shutil.which("git"), "requires git")
    def test_forced_raw_additions_are_detected_in_index(self):
        clean = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
        with tempfile.TemporaryDirectory() as scratch, patch.dict(os.environ, clean, clear=True):
            root = Path(scratch)

            def git(*args):
                subprocess.run(["git", *args], cwd=root, check=True, capture_output=True)

            git("init", "-q")
            shutil.copyfile(ROOT / ".gitignore", root / ".gitignore")
            git("add", ".gitignore")
            provenance.check_index(root)
            for name in ("experiments/output/rea/snapshot.json", "copy.decompile.json",
                         "db.rep/project", "program.gzf", "copy.instructions.json",
                         str(provenance.ASSETS / "dump.json"), "renamed.json"):
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(json.dumps({"bytes_hex" if name == "renamed.json" else "normalized_result": "fixture"}))
                if name != "renamed.json":
                    git("check-ignore", "-q", name)
                git("add", "-f", "--", name)
                path.unlink()
                with self.assertRaises(ValueError):
                    provenance.check_index(root)
                git("rm", "--cached", "-f", "--", name)
            provenance.check_index(root)


class WorkloadShapeTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def capture(self, target, counters, partial=False, workload_target=None, bridge_counters=None):
        output = self.root / f"{target}-output"
        output.mkdir()
        result_name = {
            "sfiv": "app-d3d9-sfiv-benchmark",
            "3dmark05": "app-d3d9-3dmark05",
            "3dmark06": "app-d3d9-3dmark06",
            "cop": "app-d3d9-stkcop-bench",
        }[target]
        result = output / "result.json"
        result.write_text(json.dumps({"name": result_name, "status": "pass",
                                     "returncode": -15 if partial else 0,
                                     "timed_out": partial,
                                     "dxmt9_perf_counters": counters,
                                     "dxmt9_bridge_counters": bridge_counters or {}}))
        (output / "dxmt9.log").write_text("[dxmt9-perf] fixture counters\n")
        (output / "Fixture_dxmt9.log").write_text(
            "[dxmt9-device] info: command_stream presents=10 up_shared=19 up_inline=2\n"
        )
        descriptor = self.root / f"{target}.json"
        descriptor.write_text(json.dumps({
            "name": result_name, "scene": "cop-day" if target == "cop" else target,
            "output": str(output), "returncode": 0,
            "measurement": {"timed_out": partial},
        }))
        workload_target = workload_target or {"cop": "stream"}.get(target, target)
        return shape.load_capture(descriptor, workload_target)

    def test_sfiv_up_share_guides_mix_without_rewriting_reviewed_profile(self):
        capture = self.capture("sfiv", {"draw_calls": 100, "draw_shared_up_calls": 17}, partial=True)
        profile = benchmark_profile("sfiv")
        guidance = shape.guide_patterns("sfiv", profile, capture)
        self.assertEqual(guidance["measured"]["numerator"], 17)
        self.assertEqual(guidance["measured"]["denominator"], 100)
        pattern = guidance["guided_patterns"][0]
        self.assertEqual(len(pattern), 6)
        self.assertEqual(pattern.count("UP"), 1)
        self.assertEqual(set(pattern), set(benchmarks.ACTIONS["sfiv"]))
        self.assertTrue(capture["partial"])
        self.assertEqual(capture["status"], "partial")
        self.assertEqual(capture["process_returncode"], -15)
        self.assertEqual(profile["patterns"], benchmark_profile("sfiv")["patterns"])
        guided_profile = shape.apply_guidance(profile, guidance)
        benchmarks.validate("sfiv", guided_profile)
        rows = dict(hunt.profile_inputs("sfiv", profile, 123, 64, guidance))
        self.assertEqual(rows[13]["trace"], pattern)

    def test_comparison_reports_error_and_unknown_dimensions(self):
        capture = self.capture("sfiv", {"draw_calls": 100, "draw_shared_up_calls": 17})
        projected = [dict(source="projection", trace=["UP", "Stream", "StreamOffset", "Stream"],
                          counts={"eager": {"draws": 4, "set_buffer_ops": 3}})]
        compared = shape.compare("sfiv", capture, projected)
        dimension = compared["dimensions"]["shared_up_draw_share"]
        self.assertEqual(dimension["status"], "partial")
        self.assertAlmostEqual(dimension["observed"]["decimal"], 0.17)
        self.assertAlmostEqual(dimension["projected"]["decimal"], 0.25)
        self.assertAlmostEqual(dimension["absolute_error"]["decimal"], 0.08)
        self.assertTrue(dimension["unknown"])
        self.assertEqual(compared["projected_adapter_counts"]["counts"]["projection"]["eager"]["draws"], 4)
        self.assertEqual(compared["pe_host_window_note"]["pe_last_up_shared"], 19)
        self.assertEqual(compared["pe_host_window_note"]["status"], "separate_windows_not_compared")

    def test_failed_or_unidentified_capture_cannot_guide_even_on_timeout(self):
        self.capture("sfiv", {"draw_calls": 100, "draw_shared_up_calls": 17}, partial=True)
        path = self.root / "sfiv.json"
        original = json.loads(path.read_text())
        for change in ({"returncode": 1}, {"error": "unqualified capture"}, {"measurement": {"timed_out": False}}):
            path.write_text(json.dumps(original | change))
            with self.assertRaisesRegex(ValueError, "completed capture"):
                shape.guide_patterns("sfiv", benchmark_profile("sfiv"), shape.load_capture(path, "sfiv"))
        result = self.root / "sfiv-output" / "result.json"
        data = json.loads(result.read_text())
        del data["status"]
        result.write_text(json.dumps(data))
        self.assertEqual(shape.load_capture(result, "sfiv")["status"], "failed")
        result.write_text(json.dumps(data | {"name": "not-sfiv"}))
        with self.assertRaisesRegex(ValueError, "target mismatch"):
            shape.load_capture(result, "sfiv")

    def test_captured_module_counters_and_child_environment(self):
        self.capture("sfiv", {"const_flat_upload_bytes": 8192, "pso_memo_hits": 2})
        output = self.root / "sfiv-output"
        result = output / "result.json"
        data = json.loads(result.read_text()) | {
            "binary": "fixture.exe", "launcher_env": {"FEX_DYNAMICL1CACHE": "0"},
            "fex_l1_control": {"requested": "fixed"}, "benchmark_lane": None}
        result.write_text(json.dumps(data))
        (output / "Fixture_dxmt9.log").write_text(
            "[dxmt9-device] info: indexed_constants presents=1 flat_bytes=4096 inline_bytes=48\n")
        inputs = self.root / "inputs.json"
        row = {"binary": "fixture.exe", "sha256": "a" * 64}
        inputs.write_text(json.dumps({"apps": {data["name"]: row}}))
        with self.assertRaisesRegex(ValueError, "reviewed module"):
            shape.load_capture(self.root / "sfiv.json", "sfiv")
        row["sha256"] = benchmarks.SOURCES["sfiv"][2]
        inputs.write_text(json.dumps({"apps": {data["name"]: row}}))
        capture = shape.load_capture(self.root / "sfiv.json", "sfiv")
        self.assertEqual(capture["run_identity"]["executable_sha256"], row["sha256"])
        self.assertEqual(capture["run_identity"]["fex_l1_control"]["requested"], "fixed")
        self.assertEqual(capture["pe_logs"][0]["last_indexed_snapshot"]["inline_bytes"], 48)
        self.assertEqual(shape.compare("sfiv", capture, [])["counter_units"],
                         {"const_flat_upload_bytes": "bytes", "pso_memo_hits": "count"})

    def test_indexed_share_matches_3dmark05_projection(self):
        capture = self.capture("3dmark05", {"draw_calls": 100, "draw_indexed": 98})
        projection = [dict(source="projection", trace=["Indexed", "IndexedOffset", "IndexedPair", "IndexedOther"])]
        result = shape.compare("3dmark05", capture, projection)
        dimension = result["dimensions"]["indexed_draw_share"]
        self.assertAlmostEqual(dimension["observed"]["decimal"], 0.98)
        self.assertEqual(dimension["projected"]["decimal"], 1.0)
        self.assertAlmostEqual(dimension["absolute_error"]["decimal"], 0.02)
        self.assertIn("Indexed/IndexedOffset", dimension["unknown"][0])

    def test_3dmark06_and_cop_histories_remain_unknown(self):
        for target in ("3dmark06", "cop"):
            capture = self.capture(target, {"draw_calls": 100, "draw_indexed": 96,
                                           "d3d9_buffer_lock_calls": 4,
                                           "render_split_clear": 20,
                                           "bridge_query_get_data": 1},
                                   bridge_counters={"bridge_query": 4, "bridge_query_get_data": 1})
            workload_target = "3dmark06" if target == "3dmark06" else "stream"
            result = shape.compare(workload_target, capture, [dict(source="projection", trace=["Draw"] * 4)])
            self.assertEqual(result["dimensions"]["action_mix"]["status"], "unknown")
            self.assertIsNone(result["dimensions"]["action_mix"]["absolute_error"])
            self.assertIn("draw_calls", result["captured_counters"])
            self.assertEqual(result["captured_counters"]["bridge_query_get_data"], 1)

    def test_capture_and_guidance_provenance_are_checked(self):
        capture = self.capture("sfiv", {"draw_calls": 100, "draw_shared_up_calls": 17})
        changed = dict(capture, counters={**capture["counters"], "draw_calls": 99})
        with self.assertRaisesRegex(ValueError, "invalid workload-shape"):
            shape.validate_capture(changed, "sfiv")
        with self.assertRaisesRegex(ValueError, "capture counter"):
            shape._ratio(dict(capture, counters={"draw_calls": 2, "draw_shared_up_calls": 3}),
                         "draw_shared_up_calls", "draw_calls")

    def test_temporal_campaign_and_replay_embed_capture_shape(self):
        capture = self.capture("cop", {"draw_calls": 100, "bridge_query_get_data": 1},
                               workload_target="query")
        query_profile = json.loads(COP_PROFILE.read_text())
        report = {}
        hunt.search("query", reference, 13, 64, report, query_profile, capture)
        self.assertEqual(report["workload_shape"]["dimensions"]["action_mix"]["status"], "unknown")
        hunt.replay("query", reference, json.loads(json.dumps(report)))
        damaged = json.loads(json.dumps(report))
        damaged["workload_shape_capture"]["counters"]["draw_calls"] += 1
        with self.assertRaisesRegex(ValueError, "invalid workload-shape"):
            hunt.replay("query", reference, damaged)
        for key in ("workload_shape_capture", "workload_shape", "workload_shape_guidance"):
            damaged = report.copy()
            del damaged[key]
            with self.assertRaisesRegex(ValueError, "incomplete workload-shape"):
                hunt.replay("query", reference, damaged)
        damaged = {k: v for k, v in report.items() if k not in ("workload_profile", "workload_sha256")}
        damaged.update(hits={}, inputs=[])
        with self.assertRaisesRegex(ValueError, "damaged workload profile"):
            hunt.replay("query", reference, damaged)


class WorkloadTests(unittest.TestCase):
    def test_benchmark_grammar_and_single_cut(self):
        for target in benchmarks.SOURCES:
            hunt.audit(target)
            data = benchmark_profile(target)
            rows = dict(hunt.profile_inputs(target, data, 7, 64))
            self.assertEqual(rows, dict(hunt.profile_inputs(target, data, 7, 64)))
            self.assertEqual([rows[i]["trace"] for i in range(13, 37, 6)], data["patterns"])
            for i, row in rows.items():
                if row["source"] == "perturbation":
                    self.assertEqual(row["parent"], i - 1)
                    self.assertEqual(sum(op.endswith("+cut") for op in row["trace"]), 1)
                    self.assertEqual([op.removesuffix("+cut") for op in row["trace"]], rows[i - 1]["trace"])
                    if target != "3dmark06":
                        self.assertFalse(row["trace"][0].endswith("+cut"))
            for changes in ({"target": "pass"}, {"module_sha256": "f" * 64}, {"procedures": {}},
                            {"patterns": []}, {"patterns": [["UP"] * 4]}, {"patterns": [["Draw+cut"] * 5]},
                            {"patterns": [benchmarks.ACTIONS[target] * 3]}, {"raw_result": "fixture"}):
                with self.assertRaises(ValueError):
                    benchmarks.validate(target, data | changes)
            with self.assertRaisesRegex(ValueError, "too few cases"):
                list(hunt.profile_inputs(target, data, 7, 32))

    def test_up_slices_and_two_stream_draws(self):
        def sfiv(commands):
            self.assertEqual([c[0] for c in commands], [0, 4, 13, 5, 5, 4, 13, 1])
            self.assertEqual([c[1:4] for c in commands if c[0] in (4, 5)],
                             [[0, 1, 0], [0, 0x8001, 0], [0, 0x8001, 64], [0, 1, 0]])
            return dict(steps=len(commands), draws=4, passes=1, set_buffer_ops=3, set_offset_ops=1, skip_ops=0)

        def indexed(commands):
            self.assertEqual([c[1:4] for c in commands if c[0] == 4],
                             [[0, 1, 0], [1, 3, 0], [0, 1, 64], [0, 1, 0], [1, 3, 0], [0, 2, 0]])
            self.assertEqual([c[0] for c in commands if c[0] != 4], [0, 13, 13, 1, 0, 13, 13, 1])
            return dict(steps=len(commands), draws=4, passes=2, set_buffer_ops=5, set_offset_ops=1, skip_ops=0)

        benchmarks.bindings(sfiv, ["Stream", "UP", "UP", "Stream"], "scheduled")
        benchmarks.bindings(indexed, ["IndexedPair", "IndexedOffset", "IndexedPair+cut", "IndexedOther"], "scheduled")

    def test_3dmark06_color_and_depth_only(self):
        def inspect(commands):
            self.assertEqual([(c[7], c[1]) for c in commands if c[0] == 0],
                             [(0, 1), (0, 1), (1, 1), (1, 2), (1, 2), (1, 2)])
            self.assertEqual([c[2:4] for c in commands if c[0] == 2], [[1, 0], [3, 0], [3, 0]])
            return dict(steps=len(commands), draws=6, chunks=2, passes=6, depth=1, stencil=0)
        cop.render_pass(inspect, ["Color", "SwitchRT", "SwitchDS", "ColorDepth", "ColorDepth+cut"], "scheduled")

    def test_r2_templates_and_perturbations(self):
        for target, suffix in (("stream", "+retire"), ("pass", "+cut")):
            data = cop_profile(target)
            rows = dict(hunt.profile_inputs(target, data, 7, 128))
            self.assertEqual(rows, dict(hunt.profile_inputs(target, data, 7, 128)))
            self.assertEqual([rows[i]["trace"] for i in range(13, 37, 6)], data["patterns"])
            for i, row in rows.items():
                if row["source"] == "perturbation":
                    self.assertEqual(row["parent"], i - 1)
                    self.assertEqual(sum(op.endswith(suffix) for op in row["trace"]), 1)
                    self.assertEqual([op.removesuffix(suffix) for op in row["trace"]], rows[i - 1]["trace"])
            for changes in ({"target": "query"}, {"module_sha256": "f" * 64}, {"procedures": {}},
                            {"patterns": []}, {"patterns": [["Draw"] * 9]}, {"patterns": [["Reset"] * 4]}):
                with self.assertRaises(ValueError):
                    cop.validate(target, data | changes)
            with self.assertRaisesRegex(ValueError, "too few cases"):
                list(hunt.profile_inputs(target, data, 7, 32))

    def test_stream_lock_bounds_and_retire(self):
        def inspect(commands):
            writes = [cmd[:4] for cmd in commands if cmd[0] in (0, 1)]
            # VB skips one stride. IB appends contiguously. Exact fits wrap both.
            self.assertEqual(writes, [[0, 0, 4, 4], [1, 0, 0, 4], [0, 1, 0, 8], [1, 1, 0, 8]])
            self.assertEqual(commands[-2][0], 3)
            self.assertEqual(commands[-1][0], 4)
            return dict(steps=len(commands), draws=4, nooverwrite=2, discards=2,
                        seals=2, active=0, fresh=2, reused=0)
        cop.stream(inspect, ["VB1", "VB1", "IB4", "IB4"], "scheduled")

    def test_clear_masks_and_shared_depth(self):
        def inspect(commands):
            self.assertEqual([(c[7], c[1]) for c in commands if c[0] == 0],
                             [(0, 1), (1, 1), (0, 1), (0, 1)])
            self.assertEqual([c[2:4] for c in commands if c[0] == 2], [[7, 0], [6, 0], [6, 1]])
            self.assertEqual(commands[-1][0], 7)
            return dict(steps=len(commands), draws=5, chunks=2, passes=4, depth=1, stencil=1)
        cop.render_pass(inspect, ["Offscreen", "Draw", "Back+cut", "Rect"], "scheduled")

    def test_projection_coverage_and_replay(self):
        data = json.loads(COP_PROFILE.read_text())
        report, again, plain = {}, {}, {}
        hunt.search("query", reference, 13, 64, plain)
        hunt.search("query", reference, 13, 64, report, data)
        hunt.search("query", reference, 13, 64, again, data)
        self.assertEqual(report, again)
        self.assertEqual(plain["inputs"][:13], report["inputs"][:13])
        self.assertNotIn("projection", plain["hits"])
        self.assertEqual(plain["hits"]["fresh"], report["hits"]["fresh"])
        self.assertGreater(report["hits"]["feedback"], 0)
        buckets = set()
        for i, row in enumerate(report["inputs"]):
            if row.get("source") != "projection":
                continue
            count = row["counts"]["grouped"]["pending_polls"]
            buckets.add(count)
            self.assertEqual(row["trace"].count("Flush"), count + 1)
            child = report["inputs"][i + 1]
            self.assertEqual((child["source"], child["parent"]), ("perturbation", i))
            self.assertNotEqual(row["trace"], child["trace"])
            self.assertEqual(child["trace"].count("Flush"), count + 1)
        self.assertEqual(buckets, {0, 2, 20})
        hunt.replay("query", reference, json.loads(json.dumps(report)))
        report["inputs"][13]["counts"]["off"]["pending_polls"] += 1
        with self.assertRaisesRegex(ValueError, "workload replay"):
            hunt.replay("query", reference, report)
        data["weights"][0] += 1
        with self.assertRaisesRegex(ValueError, "damaged workload"):
            hunt.replay("query", reference, report)

    def test_profile_guardrails(self):
        data = json.loads(COP_PROFILE.read_text())
        for target, cases, patched in [
                ("buffer", 64, {}), ("query", 26, {}), ("query", 64, {"module_sha256": "abc"}),
                ("query", 64, {"weights": [True] * 21}), ("query", 64, {"weights": [0] * 21}),
                ("query", 64, {"weights": [1] * 22}), ("query", 64, {"trace": ["Reset"]})]:
            with self.subTest(target=target, cases=cases, patched=patched), self.assertRaises(ValueError):
                hunt.search(target, reference, 13, cases, {}, data | patched)

    def test_probe_and_static_evidence(self):
        with tempfile.TemporaryDirectory() as scratch:
            renderer = Path(scratch) / "renderer.dll"
            renderer.write_bytes(b"fixture")
            evidence = dict(operation="procedure_pseudo_code", normalized_result="local only",
                            subject=dict(identity=dict(sha256=profile.sha(renderer))),
                            parameters=dict(procedure="ram:0x123"), evidence_id="ev_" + "a" * 64)
            static = profile.build(renderer, evidence)
            self.assertIsNone(static["capture"])
            self.assertNotIn("local only", json.dumps(static))
            self.assertEqual(sum(static["weights"]), 4)
            renderer.write_bytes(b"other")
            with self.assertRaisesRegex(ValueError, "renderer mismatch"):
                profile.build(renderer, evidence)

    def test_probe_history_window_and_clipping(self):
        def episode(issue, frame, polls, epoch=1, kind=9):
            row = [0] * 30
            row[:6] = [1, 1, epoch, issue, kind, frame]
            row[9:15] = [int(polls > 1), 1, frame + 1, polls, polls, polls - 1]
            return profile.EPISODE.pack(*row)

        rows = [episode(1, 9, 3), episode(2, 10, 1), episode(3, 11, 1), episode(4, 12, 2),
                episode(5, 13, 90), episode(1, 14, 2, epoch=2), episode(2, 15, 2, epoch=2),
                episode(1, 13, 1, kind=8)]
        diag = dict(tag="test", low=10, high_exclusive=15,
                    checks=dict(pid=5, freq=10, ends=len(rows), all_polls=102))
        with tempfile.TemporaryDirectory() as scratch:
            path = Path(scratch) / "test.pe"
            raw = profile.HEADER.pack(10, 5, len(rows)) + b"".join(rows)
            path.write_bytes(raw + b"padding")
            capture, counts = profile.calibrate(path, diag)
            self.assertEqual(counts, {0: 2, 20: 1})
            self.assertEqual((capture["resolved"], capture["pending"], capture["clipped"]), (5, 3, 1))
            path.write_bytes(raw[:-1])
            with self.assertRaisesRegex(ValueError, "truncated"):
                profile.calibrate(path, diag)
            diag["checks"]["pid"] += 1
            with self.assertRaisesRegex(ValueError, "identity"):
                profile.calibrate(path, diag)


class FamilyTlcProjectionTests(unittest.TestCase):
    def test_audit_family_controls_and_hunt_audit(self):
        for target in family_monitors.FAMILY_CONTROLS:
            with self.subTest(target=target):
                digests = family_monitors.audit_family_controls(target, ROOT)
                self.assertTrue(digests)
                self.assertEqual(hunt.audit(target), digests)
        with self.assertRaises(ValueError):
            family_monitors.audit_family_controls("unknown", ROOT)

    def test_project_all_six_models_and_negative_controls(self):
        cases = [
            (
                "PassStoreElisionRefinement",
                "ObservedDepthStencilMatchesReference",
                "Error: Invariant ObservedDepthStencilMatchesReference is violated.\n"
                "State 1: <Initial predicate>\nchunk = 0, cursor = 1, passOpen = FALSE, mismatch = FALSE\n"
                "State 2: <ClosePass>\nchunk = 1, cursor = 2, passOpen = FALSE, mismatch = TRUE\n",
                ["ClosePass"],
            ),
            (
                "TbdrBarrierLiveness",
                "NoRawHazardViolation",
                "Error: Invariant NoRawHazardViolation is violated.\n"
                "State 1: <Initial predicate>\nepoch = 0, rawFault = FALSE, warFault = FALSE, wawFault = FALSE\n"
                "State 2: <ConsumerRead>\nepoch = 1, rawFault = TRUE, warFault = FALSE, wawFault = FALSE\n",
                ["ConsumerRead"],
            ),
            (
                "TbdrDeferredHazardAndAlias",
                "NoMissedDeferredRawHazard",
                "Error: Invariant NoMissedDeferredRawHazard is violated.\n"
                "State 1: <Initial predicate>\ntexWriteEpoch = 1, waitedExec = 0, waitedDeviceVis = 0, "
                "rawHazardFault = FALSE, aliasFault = FALSE, depthGroupFault = FALSE, warVisFault = FALSE\n"
                "State 2: <ConsumeDeferredOnDraw>\ntexWriteEpoch = 1, waitedExec = 0, waitedDeviceVis = 0, "
                "rawHazardFault = TRUE, aliasFault = FALSE, depthGroupFault = FALSE, warVisFault = FALSE\n",
                ["ConsumeDeferredOnDraw"],
            ),
            (
                "ComputeEncoderCoalescing",
                "NoIntraRawWawHazard",
                "Error: Invariant NoIntraRawWawHazard is violated.\n"
                "State 1: <Initial predicate>\nwrittenPending = TRUE, readPending = FALSE, "
                "rawWawFault = FALSE, warDropFault = FALSE, zeroMaskFault = FALSE\n"
                "State 2: <ReadSameTex>\nwrittenPending = TRUE, readPending = TRUE, "
                "rawWawFault = TRUE, warDropFault = FALSE, zeroMaskFault = FALSE\n",
                ["ReadSameTex"],
            ),
            (
                "MemorylessResidencyPromotion",
                "MemorylessNeverInResidency",
                "Error: Invariant MemorylessNeverInResidency is violated.\n"
                "State 1: <Initial predicate>\nisMemoryless = TRUE, inResidency = FALSE, "
                "hasTextureView = FALSE, promoted = FALSE, retireSeq = 0, lastUsedSeq = 1, "
                "residencyFault = FALSE, viewFault = FALSE, promoteMissFault = FALSE\n"
                "State 2: <AttemptResidencyAdd>\nisMemoryless = TRUE, inResidency = TRUE, "
                "hasTextureView = FALSE, promoted = FALSE, retireSeq = 0, lastUsedSeq = 1, "
                "residencyFault = TRUE, viewFault = FALSE, promoteMissFault = FALSE\n",
                ["AttemptResidencyAdd"],
            ),
            (
                "AsyncLatestFrameRing",
                "NoRecycleWhilePresenting",
                "Error: Invariant NoRecycleWhilePresenting is violated.\n"
                "State 1: <Initial predicate>\nreadySlot = 0, presentingSlot = 0, "
                "latestPublishedSerial = 0, currentGen = 1, everViolatedRecycle = FALSE, "
                "everPresentedStaleGen = FALSE\n"
                "State 2: <RecycleBad>\nreadySlot = 0, presentingSlot = 1, "
                "latestPublishedSerial = 1, currentGen = 1, everViolatedRecycle = TRUE, "
                "everPresentedStaleGen = FALSE\n",
                ["RecycleBad"],
            ),
            (
                "PresentFrameLatency",
                "SubmittedPresentsEventuallyComplete",
                "Error: Temporal property SubmittedPresentsEventuallyComplete was violated.\n"
                "State 1: <Initial predicate>\ncurrentSeqId = 1, completedSeqId = 0, stop = FALSE\n"
                "State 2: <SubmitPresent>\ncurrentSeqId = 2, completedSeqId = 0, stop = FALSE\n"
                "State 3: Stuttering\n",
                ["SubmitPresent", "Stutter"],
            ),
            (
                "CommandQueue",
                "PendingEventuallyFree",
                "Error: Temporal property PendingEventuallyFree was violated.\n"
                "State 1: <Initial predicate>\ncurrentSeqId = 1, completedSeqId = 0\n"
                "State 2: <WineCommit>\ncurrentSeqId = 2, completedSeqId = 0\n"
                "State 3: Stuttering\n",
                ["WineCommit", "Stutter"],
            ),
            (
                "DynamicBufferStagedRingRefinement",
                "NoOverwriteInFlightBacking",
                "Error: Invariant NoOverwriteInFlightBacking is violated.\n"
                "State 1: <Initial predicate>\nseq = 1, completedSeq = 0, active = \"R1\", "
                "overwriteFault = FALSE, drawMismatch = FALSE\n"
                "State 2: <LockOverwrite>\nseq = 2, completedSeq = 0, active = \"R1\", "
                "overwriteFault = TRUE, drawMismatch = FALSE\n",
                ["LockOverwrite"],
            ),
            (
                "D3d8WrapperCacheLifetime",
                "NoUseAfterFreeOnCacheHit",
                "Error: Invariant NoUseAfterFreeOnCacheHit is violated.\n"
                "State 1: <Initial predicate>\nwrapperAlive = FALSE, wrapperId = 0, extRefs = 0, "
                "cacheSlot = 1, evicting = TRUE, innerRefs = 2, uafHit = FALSE, dupWrapper = FALSE\n"
                "State 2: <WrapGetHit>\nwrapperAlive = FALSE, wrapperId = 0, extRefs = 0, "
                "cacheSlot = 1, evicting = TRUE, innerRefs = 2, uafHit = TRUE, dupWrapper = FALSE\n",
                ["WrapGetHit"],
            ),
            (
                "D3d8HandleStateBlockProtocol",
                "NoDanglingBoundShader",
                "Error: Invariant NoDanglingBoundShader is violated.\n"
                "State 1: <Initial predicate>\nd8Vs = 3, d9Vs = 3, d8BaseVtx = 0, d9BaseVtx = 0, "
                "d8Rt = 1, d9Rt = 1, d8Ds = 0, d9Ds = 0, recording = FALSE, sbLive = FALSE, "
                "fvfDisjointOk = TRUE\n"
                "State 2: <DeleteVs>\nd8Vs = 3, d9Vs = 3, d8BaseVtx = 0, d9BaseVtx = 0, "
                "d8Rt = 1, d9Rt = 1, d8Ds = 0, d9Ds = 0, recording = FALSE, sbLive = FALSE, "
                "fvfDisjointOk = TRUE\n",
                ["DeleteVs"],
            ),
        ]
        for model, prop, text, expected_actions in cases:
            with self.subTest(model=model):
                actions, states = family_monitors.project_family_tlc(model, text, prop)
                self.assertEqual(actions, expected_actions)
                self.assertEqual(len(states), 2)
                # Wrong verdict must fail closed.
                with self.assertRaisesRegex(ValueError, "wrong TLC verdict"):
                    family_monitors.project_family_tlc(model, "No error has been found.\n", prop)
                # Non-contiguous state numbering must fail closed.
                with self.assertRaisesRegex(ValueError, "missing TLC state"):
                    family_monitors.project_family_tlc(
                        model, text.replace("State 2:", "State 4:"), prop)
                # Unmapped property must fail closed.
                with self.assertRaisesRegex(ValueError, "unmapped property"):
                    family_monitors.project_family_tlc(model, text, "BogusProp")
                if "Stuttering" in text:
                    with self.assertRaisesRegex(ValueError, "incomplete liveness"):
                        family_monitors.project_family_tlc(
                            model, text.replace("State 3: Stuttering\n", ""), prop)
        # Missing required state field must fail closed.
        with self.assertRaisesRegex(ValueError, "missing TLC field"):
            family_monitors.project_family_tlc(
                "TbdrBarrierLiveness",
                "Error: Invariant NoRawHazardViolation is violated.\n"
                "State 1: <Init>\nepoch = 0, rawFault = FALSE, warFault = FALSE\n"
                "State 2: <Read>\nepoch = 1, rawFault = TRUE, warFault = FALSE\n",
                "NoRawHazardViolation",
            )

    def test_monitor_async_frame_ring(self):
        safe = [{
            "readySlot": 1, "readySerial": 3, "presentingSlot": 2,
            "latestPublishedSerial": 3, "currentGen": 1,
            "everViolatedRecycle": False, "everPresentedStaleGen": False,
        }]
        family_monitors.monitor_async_frame_ring(safe)

        recycle_bad = [dict(safe[0], everViolatedRecycle=True)]
        with self.assertRaisesRegex(query.Violation, "NoRecycleWhilePresenting"):
            family_monitors.monitor_async_frame_ring(recycle_bad, "NoRecycleWhilePresenting")

        serial_bad = [dict(safe[0], readySerial=2, latestPublishedSerial=3)]
        with self.assertRaisesRegex(query.Violation, "LatestSerialMonotone"):
            family_monitors.monitor_async_frame_ring(serial_bad, "LatestSerialMonotone")

        gen_bad = [dict(safe[0], everPresentedStaleGen=True)]
        with self.assertRaisesRegex(query.Violation, "GenerationMismatchNeverPresented"):
            family_monitors.monitor_async_frame_ring(gen_bad, "GenerationMismatchNeverPresented")


@unittest.skipUnless(NATIVE, "opt-in native adapters")
class NativeTests(unittest.TestCase):
    def test_specific_costs_survive_reduction(self):
        for target, metric, op in (("sfiv", "up_full_binds", "UP+cut"),
                                   ("3dmark06", "lost_depth_discards", "ColorDepth+cut")):
            report = {}
            hunt.search(target, RUN[target], 23, 64, report, benchmark_profile(target))
            item = report["winners"][metric]["reduced"]
            self.assertIn(op, item["trace"])
            self.assertGreater(item["pair"]["scheduled"][metric], item["pair"]["eager"][metric])

    def test_progress_witness_with_intermediate_accepted_issue(self):
        states = [("Idle", False, False), ("Open", False, False), ("Requested", True, True),
                  ("Open", False, False), ("Requested", True, True), ("Requested", True, False),
                  ("Open", True, False), ("Open", True, True)]
        text = "Error: Temporal property FlushProgress was violated.\n"
        for i, (phase, covered, polled) in enumerate(states, 1):
            text += (f'State {i}: <Next>\nphase |-> "{phase}", covered |-> {str(covered).upper()}, '
                     f'polled |-> {str(polled).upper()}, gpuReady |-> FALSE\n')
        actions, _ = query.project_tlc(text + "State 9: Stuttering\n", "FlushProgress")
        self.assertEqual(actions, ["End", "Flush"] * 2 + ["AcceptHint", "RejectHint", "Flush", "Stutter"])
        run = RUN["query"]
        self.assertEqual(run(actions), reference(actions))
        self.assertEqual((run(actions)[4]["polled"], run(actions)[4]["covered"]), (0, 1))
        query.check_control(run, actions, "FlushProgress", 1)
        with self.assertRaises(ValueError):
            run(["AcceptHint"])

    def test_static_native_profiles(self):
        for target in ("stream", "pass", *benchmarks.SOURCES):
            with self.subTest(target=target):
                campaign = {}
                data = benchmark_profile(target) if target in benchmarks.SOURCES else cop_profile(target)
                hunt.search(target, RUN[target], 12345, 128, campaign, data)
                self.assertEqual(campaign["hits"]["projection"], 19)
                self.assertEqual(campaign["hits"]["perturbation"], 19)
                for row in campaign["inputs"]:
                    if "counts" in row:
                        self.assertEqual(row["counts"]["scheduled"]["draws"], row["counts"]["eager"]["draws"])
                        if row["source"] == "projection" and target != "stream":
                            self.assertEqual(row["counts"]["scheduled"], row["counts"]["eager"])
                hunt.replay(target, RUN[target], json.loads(json.dumps(campaign)))
                campaign["inputs"][14]["counts"]["scheduled"]["draws"] += 1
                with self.assertRaisesRegex(ValueError, "workload replay"):
                    hunt.replay(target, RUN[target], campaign)

    def test_static_counter_mutations_fail_before_scoring(self):
        for target, field, prop in (("stream", "fresh", "StreamBackingLifetime"),
                                    ("pass", "depth", "AttachmentHistory"),
                                    ("sfiv", "set_offset_ops", "StreamBindingHistory"),
                                    ("3dmark05", "set_buffer_ops", "StreamBindingHistory"),
                                    ("3dmark06", "depth", "AttachmentHistory")):
            def faulty(commands):
                row = RUN[target](commands)
                if row[field]:
                    row[field] -= 1
                return row
            campaign = {}
            with self.assertRaisesRegex(query.Violation, prop):
                data = benchmark_profile(target) if target in benchmarks.SOURCES else cop_profile(target)
                hunt.search(target, faulty, 11, 64, campaign, data)
            self.assertNotIn("winners", campaign)
            self.assertEqual(campaign["failure"]["first"]["lane"], "scheduled" if target == "stream" else "eager")
            with self.assertRaisesRegex(query.Violation, prop):
                hunt.replay(target, faulty, campaign)
            with self.assertRaisesRegex(ValueError, "did not reproduce"):
                hunt.replay(target, RUN[target], campaign)

    def test_profile_against_native(self):
        campaign = {}
        hunt.search("query", RUN["query"], 12345, 128, campaign, json.loads(COP_PROFILE.read_text()))
        hunt.replay("query", RUN["query"], json.loads(json.dumps(campaign)))
        self.assertEqual(campaign["hits"]["projection"], 19)
        self.assertEqual(campaign["hits"]["perturbation"], 19)

    def test_positive_and_named_mutants(self):
        run = RUN["query"]
        self.assertEqual(set(hunt.controls(run)), set(query.CONTROLS) | {"IndividualFlushCoverage"})
        for op in ["Draw", "Decline"]:
            actions = query.PREFIX + [op, "Flush", "Flush", "Submit", "Complete", "Read"]
            rows = run(actions)
            self.assertEqual(rows, reference(actions))
            self.assertEqual((rows[3]["published"], rows[3]["covered"]), (1, 0))
            self.assertEqual(rows[-1]["flushes"], 1)
        with self.assertRaises(ValueError):
            run(["RejectHint"])

    def test_all_targets(self):
        for target, run in RUN.items():
            with self.subTest(target=target):
                report = {}
                hunt.search(target, run, 12345, 64, report)
                self.assertEqual(set(report["winners"]), set(hunt.OBJECTIVES[target]))
                hunt.replay(target, run, json.loads(json.dumps(report)))


if __name__ == "__main__":
    unittest.main()
