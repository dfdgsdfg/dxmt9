#!/usr/bin/env python3
"""Unit tests for the thin scripts/verify/ orchestrator and binding auditor."""
from __future__ import annotations

from pathlib import Path
import shutil
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from scripts.verify.binding_audit import audit, parse_binding_line
from scripts.verify.impact import compute_impact
from scripts.verify.matrix import build_matrix, render_markdown


class VerifyOrchestratorTests(unittest.TestCase):
    def test_repo_binding_audit_passes(self) -> None:
        errors = audit(ROOT)
        self.assertEqual(errors, [])

    def test_parse_binding_line(self) -> None:
        parsed = parse_binding_line(
            "// @formal-binding: domain=rings lean=Dxmt9Rings.CommandRing tla=formal/tla/rings/SharedCommandRing.tla"
        )
        self.assertEqual(
            parsed,
            {
                "domain": "rings",
                "lean": "Dxmt9Rings.CommandRing",
                "tla": "formal/tla/rings/SharedCommandRing.tla",
            },
        )
        self.assertIsNone(parse_binding_line("// ordinary comment"))

    def test_binding_audit_rejects_unknown_domain_and_missing_targets(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "formal/lean/Dxmt9Rings").mkdir(parents=True)
            (root / "formal/lean/Dxmt9Rings/CommandRing.lean").write_text("-- stub\n")
            (root / "formal/tla/rings").mkdir(parents=True)
            (root / "formal/tla/rings/Model.tla").write_text("---- MODULE Model ----\n")
            (root / "formal/tla/rings/Model.cfg").write_text("")
            (root / "formal/tla/MANIFEST.toml").write_text(
                '[counts]\nsafety = 1\nprogress = 0\ncounterexample = 0\ntotal = 1\n'
                '[generated]\ndir = "generated"\ntables = []\n'
                '[[model]]\nname = "Model"\ndomain = "rings"\n'
            )
            (root / "specs").mkdir()
            (root / "specs/s.md").write_text("# s\n")
            (root / "src").mkdir()
            (root / "src/good.hpp").write_text(
                "#pragma once\n// @formal-binding: domain=rings lean=Dxmt9Rings.CommandRing tla=formal/tla/rings/Model.tla\n"
            )
            (root / "src/bad.hpp").write_text(
                "#pragma once\n// @formal-binding: domain=ghost lean=Dxmt9Rings.Missing tla=formal/tla/rings/Missing.tla\n"
            )
            (root / "formal/MANIFEST.toml").write_text(
                '[meta]\nschema = "dxmt9.formal-manifest.v1"\nlean_dir = "formal/lean"\n'
                'tla_dir = "formal/tla"\ntla_manifest = "formal/tla/MANIFEST.toml"\n'
                '[[domain]]\nname = "rings"\nspec = "specs/s.md"\nrequirements = ["R-VERIF-10"]\n'
                'lean_modules = ["Dxmt9Rings.CommandRing"]\ntla_domain = "rings"\n'
                'generated_headers = []\nbound_sources = ["src/good.hpp"]\n'
                'verification_tests = []\ngpu_oracles = []\nexclusions = []\n'
            )
            errors = audit(root)
            self.assertTrue(any("unknown domain 'ghost'" in e for e in errors), errors)
            self.assertTrue(any("missing Lean module 'Dxmt9Rings.Missing'" in e for e in errors), errors)
            self.assertTrue(any("missing TLA model 'formal/tla/rings/Missing.tla'" in e for e in errors), errors)
            self.assertTrue(any("not registered in formal/MANIFEST.toml bound_sources" in e for e in errors), errors)

    def test_impact_mapping_for_bound_source_and_generated_header(self) -> None:
        plan = compute_impact(
            [
                "src/d3d9/wire/generated/d3d9_lock_flags_tables.generated.hpp",
                "src/dxmt9/shader/dxmt9_shader_varying_linkage.hpp",
            ],
            ROOT,
        )
        self.assertIn("resources", plan["impacted_domains"])
        self.assertIn("shader", plan["impacted_domains"])
        self.assertTrue(plan["need_generate_lean"])
        self.assertIn("semantics", plan["lean_suites"])
        self.assertIn("dxmt9-semantics-lean-differential-spec", plan["verification_tests"])

    def test_matrix_renders_markdown(self) -> None:
        rows = build_matrix(ROOT)
        self.assertGreaterEqual(len(rows), 10)
        md = render_markdown(rows)
        self.assertIn("| Domain | Lean | TLA+ |", md)
        self.assertIn("`shader`", md)
        self.assertIn("`rings`", md)

    def test_tri_oracle_offline_replay_passes(self) -> None:
        from scripts.check.verify_tla_tri_oracle import CORE_CASES, run_tri_oracle

        rc, receipt = run_tri_oracle(ROOT, ROOT / "build", live_tlc=False, run_cpp=False, strict=False)
        self.assertEqual(rc, 0, receipt["errors"])
        self.assertEqual(receipt["models_checked"], len(CORE_CASES))
        self.assertGreaterEqual(receipt["models_checked"], 36)
        self.assertEqual(receipt["families_checked"], 8)


if __name__ == "__main__":
    unittest.main()
