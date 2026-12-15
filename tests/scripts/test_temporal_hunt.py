#!/usr/bin/env python3
"""Default model and monitor checks plus opt-in native schedule tests."""
import ctypes as ct
import json
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/run_suites"))
import hunt_temporal as hunt
import query_monitor as query

NATIVE = sys.argv[1:2] == ["--native"]
if NATIVE:
    RUN = {key: hunt.adapter(ct.CDLL(str(Path(path).resolve())), key)
           for key, path in zip(hunt.ADAPTERS, sys.argv[2:], strict=True)}
    del sys.argv[1:]


def reference(actions, grouped=True, control=0):
    return list(query.reference(actions, grouped))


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


@unittest.skipUnless(NATIVE, "opt-in native adapters")
class NativeTests(unittest.TestCase):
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
