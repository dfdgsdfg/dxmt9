#!/usr/bin/env python3
"""Deterministic negative controls for the Ephyra registry."""
from __future__ import annotations

import hashlib
import importlib.util
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("check_ephyra_manifest", ROOT / "scripts/check/check_ephyra_manifest.py")
assert SPEC and SPEC.loader
CHECK = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(CHECK)


class ManifestTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.base = self.root / "tests/verification/fuzz"
        (self.base / "seeds").mkdir(parents=True)
        self.seed = self.base / "seeds/min.bin"
        self.seed.write_bytes(b"minimal deterministic seed")
        self.sha = hashlib.sha256(self.seed.read_bytes()).hexdigest()
        self.dest = self.root / "tests/native/regression.cpp"
        self.dest.parent.mkdir(parents=True)
        self.dest.write_text(f"// [ephyra-provenance]\n// campaign_id: campaign-1\n// seed: tests/verification/fuzz/seeds/min.bin\n// seed_sha256: {self.sha}\n")
        source = ROOT / "tests/verification/fuzz"
        (self.root / "specs").symlink_to(ROOT / "specs")
        (self.root / "formal").symlink_to(ROOT / "formal")
        for path in [*source.glob("*_abi.*"), source / "meson.build", source / "src"]:
            (self.base / path.name).symlink_to(path)
        self.targets = (source / "MANIFEST.toml").read_text().split("[[campaign]]")[0]
        self.text = self.targets + f'''
[[campaign]]
campaign_id = "campaign-1"
target_id = "v2_wire_validator"
dxmt9_commit = "{'a' * 40}"
ephyra_commit = "{'b' * 40}"
oracle_kind = "parser-memory-safety"
oracle_date = "2026-12-05"
build_flags = ["-fcoverage-mapping"]
coverage_before = {{ lines_pct = 0.0 }}
coverage_after = {{ lines_pct = 1.0 }}
counterexample_sha256 = ["{self.sha}"]
graduated_regressions = ["tests/native/regression.cpp"]
[[seed]]
file = "seeds/min.bin"
sha256 = "{self.sha}"
campaign_id = "campaign-1"
target_id = "v2_wire_validator"
kind = "correctness-counterexample"
perf_corpus = false
graduated_to = ["tests/native/regression.cpp"]
'''

    def audit(self, text=None):
        manifest = self.base / "MANIFEST.toml"
        manifest.write_text(self.text if text is None else text)
        return CHECK.audit(manifest, self.root)

    def test_valid(self):
        self.assertEqual(self.audit(), [])

    def test_target_parity(self):
        self.assertTrue(any("unknown TLA model" in e for e in self.audit(
            self.text.replace("QuerySeqId", "MissingQueryModel"))))
        self.assertTrue(any("target parity" in e for e in self.audit(
            self.text.replace('driver = "direct_encoder"', 'driver = "missing"'))))
        self.assertTrue(any("missing ABI entry" in e for e in self.audit(
            self.text.replace("dxmt9_ephyra_direct_encoder", "dxmt9_ephyra_wrong"))))

    def test_campaign_fields(self):
        for field in ("oracle_date", "ephyra_commit", "dxmt9_commit", "build_flags",
                      "coverage_before", "coverage_after", "counterexample_sha256", "graduated_regressions"):
            with self.subTest(field=field):
                self.assertTrue(any(field in e for e in self.audit(self.text.replace(
                    f"\n{field} =", f"\nmissing_{field} ="))))

    def test_perf_requires_counts_and_benchmark_link(self):
        errors = self.audit(self.text.replace("perf_corpus = false", "perf_corpus = true"))
        for key in ("seed_id", "workload_class", "draw_count", "record_count", "benchmark graduation"):
            self.assertTrue(any(key in e for e in errors))

    def test_bad_enums(self):
        for old in ('external-not-vendored', 'active', 'parser-memory-safety', 'correctness-counterexample'):
            with self.subTest(enum=old):
                self.assertTrue(any("invalid " in e for e in self.audit(self.text.replace(f'"{old}"', '"bad-enum"'))))

    def test_missing_disk_seed(self):
        self.seed.unlink()
        self.assertTrue(any("missing disk seed" in e for e in self.audit()))

    def test_unregistered_disk_seed(self):
        (self.base / "seeds/extra.bin").write_bytes(b"extra")
        self.assertTrue(any("parity" in e for e in self.audit()))

    def test_mismatched_sha256(self):
        self.seed.write_bytes(b"changed")
        self.assertTrue(any("SHA-256 mismatch" in e for e in self.audit()))

    def test_dangling_graduated_to(self):
        self.dest.unlink()
        self.assertTrue(any("dangling graduated_to" in e for e in self.audit()))

    def test_missing_back_reference(self):
        self.dest.write_text("// not provenance\n")
        self.assertTrue(any("missing [ephyra-provenance]" in e for e in self.audit()))

    def test_wrong_back_reference_digest(self):
        self.dest.write_text(self.dest.read_text().replace(self.sha, "0" * 64))
        self.assertTrue(any("back-reference" in e for e in self.audit()))

    def test_empty_exclusions(self):
        import re
        text = re.sub(r'exclusions = \[[^\n]*\]', 'exclusions = []', self.text)
        self.assertTrue(any("empty exclusions" in e for e in self.audit(text)))

    def test_duplicate_seed(self):
        self.assertTrue(any("duplicate seed" in e for e in self.audit(self.text + self.text[self.text.index('[[seed]]'):])) )

    def test_reverse_link(self):
        self.assertTrue(any("unregistered [ephyra-provenance]" in e
                            for e in self.audit(self.text.replace('graduated_to = ["tests/native/regression.cpp"]', 'graduated_to = []'))))

    def test_unregistered_metal_regression(self):
        self.dest.with_suffix(".mm").write_text(self.dest.read_text())
        self.assertTrue(any("unregistered [ephyra-provenance]" in e for e in self.audit()))

    def test_empty_registry(self):
        (self.base / "seeds/min.bin").unlink()
        self.dest.unlink()
        self.assertEqual(self.audit(self.targets), [])


if __name__ == "__main__":
    unittest.main()
