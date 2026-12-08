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


if __name__ == "__main__":
    unittest.main()
