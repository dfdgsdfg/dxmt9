#!/usr/bin/env python3
"""Deterministic negative controls for the shader AGX verification manifest audit."""
from __future__ import annotations

import hashlib
import importlib.util
from pathlib import Path
import re
import shutil
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location(
    "check_shader_agx_manifest",
    ROOT / "scripts/check/check_shader_agx_manifest.py",
)
assert SPEC and SPEC.loader
CHECK = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(CHECK)

AUDIT_SPEC = importlib.util.spec_from_file_location(
    "audit_shader_agx",
    ROOT / "scripts/check/audit_shader_agx.py",
)
assert AUDIT_SPEC and AUDIT_SPEC.loader
AUDIT = importlib.util.module_from_spec(AUDIT_SPEC)
AUDIT_SPEC.loader.exec_module(AUDIT)


class ShaderAgxManifestTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        for rel in (
            "subprojects/applegpu/NOTICE.dxmt9",
            "subprojects/applegpu/PINNED.md",
            "scripts/check/check_applegpu_pin.py",
        ):
            dest = self.root / rel
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / rel, dest)

        self.base = self.root / "tests/native/shader/agx"
        shutil.copytree(ROOT / "tests/native/shader/agx/fixtures", self.base / "fixtures")
        self.manifest = self.base / "MANIFEST.toml"
        self.text = (ROOT / "tests/native/shader/agx/MANIFEST.toml").read_text(encoding="utf-8")

    def audit(self, text: str | None = None) -> list[str]:
        self.manifest.write_text(self.text if text is None else text, encoding="utf-8")
        return CHECK.audit(self.manifest, self.root)

    def test_valid(self):
        self.assertEqual(self.audit(), [])

    def test_bad_enums(self):
        for old in ("third-party-bsd3-dev-only", "control-msl", "rgba8unorm", "active"):
            with self.subTest(enum=old):
                self.assertTrue(any("invalid " in e
                                    for e in self.audit(self.text.replace(f'"{old}"', '"bad-enum"', 1))))

    def test_bad_license(self):
        self.assertTrue(any("BSD-3-Clause" in e
                            for e in self.audit(self.text.replace('"BSD-3-Clause"', '"MIT"', 1))))

    def test_missing_disk_fixture(self):
        (self.base / "fixtures/control_half_fp16.metal").unlink()
        self.assertTrue(any("missing control fixture" in e for e in self.audit()))

    def test_unregistered_disk_fixture(self):
        (self.base / "fixtures/extra.metal").write_text("// extra\n", encoding="utf-8")
        self.assertTrue(any("fixture parity mismatch" in e for e in self.audit()))

    def test_mismatched_sha256(self):
        target = self.base / "fixtures/control_half_fp16.metal"
        target.write_text(target.read_text(encoding="utf-8") + "\n// drift\n", encoding="utf-8")
        self.assertTrue(any("SHA-256 mismatch" in e for e in self.audit()))

    def test_empty_exclusions(self):
        text = re.sub(r'exclusions = \[[^\]]*\]', 'exclusions = []', self.text, count=1)
        self.assertTrue(any("empty " in e and "exclusions" in e for e in self.audit(text)))

    def test_missing_negative_control(self):
        text = self.text.replace("expect_min_vs_stack_ops = 1", "expect_min_vs_stack_ops = 0")
        self.assertTrue(any("negative spill control" in e for e in self.audit(text)))

    def test_path_escape(self):
        text = self.text.replace("fixtures/control_half_fp16.metal", "../../outside.metal")
        self.assertTrue(any("outside fixtures" in e for e in self.audit(text)))


class AuditShaderAgxMetricsTests(unittest.TestCase):
    def test_half_regs_and_uniform_halves(self):
        asm = "\n".join(
            [
                "0000: 12345678  uniform_store 2, i16, xy, 0, r0l_r0h, 28",
                "0008: 12345678  uniform_store 2, i32, xyzw, 0, r1_r2_r3_r4, 40",
                "0010: 12345678  fadd32 r6l, u10, u14h",
            ]
        )
        m = AUDIT.analyze_disassembly(asm)
        self.assertEqual(m["max_gpr"], 6)
        # r6l => half index 12 => 13 peak half-regs
        self.assertEqual(m["peak_half_regs"], 13)
        self.assertEqual(m["agx3b_cliff_threshold"], 0)
        # uniform_store i32 xyzw at 40 => 40 + 8 = 48 written; u14h => half 29 => 30 read
        self.assertEqual(m["uniform_halves_written"], 48)
        self.assertEqual(m["uniform_halves_read"], 30)
        self.assertEqual(m["peak_uniform_halves"], 48)
        self.assertEqual(m["cprog_over_cap"], 0)

    def test_cprog_over_cap_detection(self):
        asm_ok = "0000: 12345678  uniform_store 2, i16, xyzw, 0, r0_r1, 496\n"
        asm_over = "0000: 12345678  uniform_store 2, i32, xyzw, 0, r0_r1_r2_r3, 498\n"
        self.assertEqual(AUDIT.analyze_disassembly(asm_ok)["peak_uniform_halves"], 500)
        self.assertEqual(AUDIT.analyze_disassembly(asm_ok)["cprog_over_cap"], 0)
        self.assertEqual(AUDIT.analyze_disassembly(asm_over)["peak_uniform_halves"], 506)
        self.assertEqual(AUDIT.analyze_disassembly(asm_over)["cprog_over_cap"], 1)

    def test_agx3b_occupancy_cliff_classification(self):
        self.assertEqual(AUDIT.classify_agx3b_occupancy_cliff(104), 0)
        self.assertEqual(AUDIT.classify_agx3b_occupancy_cliff(105), 104)
        self.assertEqual(AUDIT.classify_agx3b_occupancy_cliff(112), 104)
        self.assertEqual(AUDIT.classify_agx3b_occupancy_cliff(113), 112)
        self.assertEqual(AUDIT.classify_agx3b_occupancy_cliff(121), 0)
        self.assertEqual(AUDIT.classify_agx3b_occupancy_cliff(129), 128)
        self.assertEqual(AUDIT.classify_agx3b_occupancy_cliff(161), 160)
        self.assertEqual(AUDIT.classify_agx3b_occupancy_cliff(176), 160)
        self.assertEqual(AUDIT.classify_agx3b_occupancy_cliff(177), 0)

    def test_evaluate_uniform_and_half_reg_expectations(self):
        metrics = {
            "vertex_main": {**AUDIT.empty_metrics(), "peak_half_regs": 20, "peak_uniform_halves": 40},
            "fragment_main": {**AUDIT.empty_metrics(), "peak_half_regs": 110, "peak_uniform_halves": 120},
            "fragment_prolog": {**AUDIT.empty_metrics(), "peak_uniform_halves": 506},
        }
        self.assertEqual(
            AUDIT.evaluate_case_expectations(
                {
                    "expect_max_vs_half_regs": 24,
                    "expect_max_fs_half_regs": 112,
                    "expect_max_vs_uniform_halves": 64,
                },
                metrics,
            ),
            [],
        )
        failures = AUDIT.evaluate_case_expectations(
            {"expect_max_fs_uniform_halves": 500, "expect_max_fs_half_regs": 104},
            metrics,
        )
        self.assertEqual(len(failures), 2)
        self.assertTrue(any("fs.uniform_halves=506 > 500" in f for f in failures))
        self.assertTrue(any("fs.peak_half_regs=110 > 104" in f for f in failures))


if __name__ == "__main__":
    unittest.main()
