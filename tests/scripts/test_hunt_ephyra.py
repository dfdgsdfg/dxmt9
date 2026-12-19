#!/usr/bin/env python3
"""Search controls that run without Cargo, a dylib or Metal."""
import importlib.util
import json
from pathlib import Path
import sys
import tempfile
import tomllib
import unittest

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("hunt", ROOT / "tests/verification/hunt/hunt_ephyra.py")
H = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(H)
NATIVE = len(sys.argv) == 3 and sys.argv[1] == "--native"
if NATIVE:
    H.LIB = Path(sys.argv[2]).resolve()
    del sys.argv[1:]


def measure(blob):
    # Decode the wire tables, independently of the generator's operation names.
    _, _, _, _, _, records, offset, handles = H.struct.unpack_from("<8I", blob)
    draws, splits, opens, prior = 0, 0, 0, False
    for i in range(records):
        op = H.struct.unpack_from("<I", blob, 48 + 32 * i)[0]
        if op == 20:
            prior = False
        if op == 1:
            draws += 1
            alias = H.struct.unpack_from("<I", blob, offset + 16 * draws + 8)[0] == 3
            splits += int(prior and alias)
            opens += int(not prior or alias)
            prior = True
    if handles != draws + 1:
        raise ValueError("wrong handle count")
    common = dict(error=0, draws=draws, records=records, raw_splits=splits, warm_heap_allocs=0)
    return dict(off=dict(common, committed_sub_cbs=1), per_pass=dict(common, committed_sub_cbs=opens))


class SearchTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.out = Path(temp.name)
        self.path = self.out / "report.json"
        self.report = dict(schema=1, target="direct-encoder", cases=64, campaign_id="test")

    def save(self):
        self.path.write_text(json.dumps(self.report))

    @unittest.skipUnless(NATIVE, "requires the opt-in DirectWire adapter")
    def test_frozen_wire_and_invalid_envelopes(self):
        native = H.measure_wire()
        registry = ROOT / "tests/verification/fuzz/MANIFEST.toml"
        seeds = {s["seed_id"]: s for s in tomllib.loads(registry.read_text())["seed"] if s["perf_corpus"]}
        for metric, trace in (("raw_splits", ("A",) * 4), ("extra_commits", ("D", "PD", "PD", "PD"))):
            item = seeds[metric]
            blob = (registry.parent / item["file"]).read_bytes()
            self.assertEqual(H.wire(trace), blob)
            pair = native(blob)
            self.assertIsNone(H.check(trace, pair))
            self.assertEqual(str(H.score(metric, pair)), item["reduced_score"])
            for malformed in (b"", blob[:-1], H.words(99) + blob[4:]):
                self.assertEqual([p["error"] for p in native(malformed).values()], [1, 1])
        H.search(12345, 64, native, self.report)
        H.write_manifest(self.out, self.report)
        self.save()
        self.assertEqual(H.replay_report(self.path, native), 0)

    def test_deterministic_feedback_and_reduction(self):
        H.search(12345, 64, measure, self.report)
        other = {}
        H.search(12345, 64, measure, other)
        self.assertEqual(self.report["inputs"], other["inputs"])
        self.assertEqual(self.report["winners"], other["winners"])
        self.assertGreater(self.report["hits"]["feedback"], 0)
        for i, item in enumerate(self.report["inputs"]):
            if item["parent"] is not None:
                self.assertLess(item["parent"], i)
                self.assertNotEqual(item["trace"], self.report["inputs"][item["parent"]]["trace"])
        for best in self.report["winners"].values():
            reduced = best["reduced"]
            self.assertLess(len(reduced["trace"]), len(best["trace"]))
            self.assertGreaterEqual(H.Fraction(reduced["score"]), H.Fraction(reduced["threshold"]))
        H.write_manifest(self.out, self.report)
        self.save()
        self.assertEqual(H.replay_report(self.path, measure), 0)
        binary = self.out / "raw_splits.bin"
        binary.write_bytes(binary.read_bytes()[:-1])
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            H.replay_report(self.path, measure)
        H.write_manifest(self.out, self.report)
        del self.report["winners"]["raw_splits"]["reduced"]["sha256"]
        self.save()
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            H.replay_report(self.path, measure)

    def test_missing_coverage(self):
        with self.assertRaisesRegex(ValueError, "four cases"):
            H.search(1, 0, measure, self.report)

        def flat(blob):
            pair = measure(blob)
            pair["per_pass"]["committed_sub_cbs"] = 1
            return pair

        with self.assertRaisesRegex(ValueError, "scenario missing"):
            H.search(1, 64, flat, self.report)
        self.assertEqual(self.report["status"], "incomplete")

    def test_oracle_failure_cannot_be_ranked(self):
        def broken(blob):
            pair = measure(blob)
            pair["off"]["raw_splits"] += 1
            return pair

        with self.assertRaisesRegex(ValueError, "raw-splits"):
            H.search(12345, 64, broken, self.report)
        self.assertNotIn("winners", self.report)
        self.assertTrue(self.report["failure"]["reproduced"])
        self.save()
        self.assertEqual(H.replay_report(self.path, broken), 1)
        with self.assertRaisesRegex(ValueError, "observed None"):
            H.replay_report(self.path, measure)

    def test_incomplete_and_budget_are_distinct(self):
        for code, status in ((1, "incomplete"), (6, "failed"), (8, "failed"), (9, "incomplete")):
            def fault(blob):
                pair = measure(blob)
                pair["off"]["error"] = code
                return pair

            with self.assertRaises(ValueError):
                H.search(1, 64, fault, self.report)
            self.assertEqual(self.report["status"], status)


if __name__ == "__main__":
    unittest.main()
