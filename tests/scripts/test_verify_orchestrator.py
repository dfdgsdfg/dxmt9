#!/usr/bin/env python3
"""Unit tests for the thin scripts/verify/ orchestrator and binding auditor."""
from __future__ import annotations

from pathlib import Path
import shutil
import subprocess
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

    def test_binding_audit_rejects_comment_bypass_dead_pair_domain_mismatch_and_bad_ns(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "formal/lean/Dxmt9Semantics").mkdir(parents=True)
            (root / "formal/lean/Dxmt9Semantics/Real.lean").write_text(
                "namespace Dxmt9Semantics.Real\ndef helper : Nat := 1\nend Dxmt9Semantics.Real\n"
            )
            (root / "formal/lean/Dxmt9Semantics/Other.lean").write_text(
                "namespace Dxmt9Semantics.Other\ndef otherFn : Nat := 2\nend Dxmt9Semantics.Other\n"
            )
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
            (root / "src/generated").mkdir(parents=True)
            (root / "src/generated/foo.generated.hpp").write_text(
                "#pragma once\n"
                "// @lean-extracted: Wrong.Namespace.helper\n"
                "[[nodiscard]] inline constexpr int deadA() noexcept { return deadB(); }\n"
                "[[nodiscard]] inline constexpr int deadB() noexcept { return deadA(); }\n"
            )
            (root / "src/comment_only.cpp").write_text(
                '// #include "foo.generated.hpp"\n'
                "/* deadA(); */\n"
                "// @formal-binding: domain=rings lean=Dxmt9Semantics.Other tla=formal/tla/rings/Model.tla\n"
            )
            (root / "formal/MANIFEST.toml").write_text(
                '[meta]\nschema = "dxmt9.formal-manifest.v1"\nlean_dir = "formal/lean"\n'
                'tla_dir = "formal/tla"\ntla_manifest = "formal/tla/MANIFEST.toml"\n'
                '[[generated_header]]\nkey = "foo"\ntarget = "src/generated/foo.generated.hpp"\n'
                'domain = "rings"\nlean_module = "Dxmt9Semantics.Real"\nrequirements = []\n'
                '[[domain]]\nname = "rings"\nspec = "specs/s.md"\nrequirements = []\n'
                'lean_modules = ["Dxmt9Semantics.Real"]\ntla_domain = "rings"\n'
                'generated_headers = ["src/generated/foo.generated.hpp"]\n'
                'bound_sources = ["src/comment_only.cpp"]\n'
                'verification_tests = []\ngpu_oracles = []\nexclusions = []\n'
            )
            errors = audit(root)
            self.assertTrue(
                any("foo.generated.hpp is not #include'd" in e for e in errors), errors
            )
            self.assertTrue(any("::deadA has 0 callers in src/" in e for e in errors), errors)
            self.assertTrue(any("::deadB has 0 callers in src/" in e for e in errors), errors)
            self.assertTrue(
                any("lean module 'Dxmt9Semantics.Other' is not registered under domain 'rings'" in e for e in errors),
                errors,
            )
            self.assertTrue(
                any("Wrong.Namespace.helper" in e for e in errors), errors
            )

    def test_impact_mapping_for_bound_source_and_generated_header(self) -> None:
        plan = compute_impact(
            [
                "src/d3d9/wire/generated/d3d9_lock_flags_tables.generated.hpp",
                "src/dxmt9/shader/abi/dxmt9_shader_varying_linkage.hpp",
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

        bin_dir = ROOT / "formal/lean/.lake/build/bin"
        all_built = all(
            (bin_dir / name).is_file()
            for name in (
                "dxmt9-ring-lean-oracle",
                "dxmt9-state-lean-oracle",
                "dxmt9-formal-lean-oracle",
                "dxmt9-semantics-lean-oracle",
            )
        )
        rc, receipt = run_tri_oracle(
            ROOT, ROOT / "build", live_tlc=False, run_cpp=False, strict=all_built
        )
        if all_built:
            self.assertEqual(rc, 0, receipt["errors"])
            self.assertEqual(receipt["status"], "pass")
            self.assertEqual(receipt["structural_audit_status"], "pass")
            self.assertEqual(receipt["tlc_counterexample_verification"], "not-run-offline")
            self.assertFalse(receipt["live_tlc_verified"])
            self.assertIn("tool_checks", receipt)
            self.assertTrue(all(r["lean_status"] == "pass" for r in receipt["results"]))
            self.assertTrue(
                all(
                    r["lean_query_kind"] in ("transition_replay", "policy_predicate")
                    for r in receipt["results"]
                )
            )
            self.assertTrue(all(not r["tla_counterexample_verified"] for r in receipt["results"]))
            self.assertTrue(all(r["tla_status"] == "manifest-only" for r in receipt["results"]))
            self.assertTrue(
                all(r["tla_counterexample_replay_status"] == "not-run-offline" for r in receipt["results"])
            )
        else:
            self.assertIn(rc, (0, 77), receipt["errors"])
        self.assertEqual(receipt["models_checked"], len(CORE_CASES))
        self.assertGreaterEqual(receipt["models_checked"], 36)
        self.assertEqual(receipt["families_checked"], 8)

    def test_prove_tla_zero_match_filter_fails(self) -> None:
        res = subprocess.run(
            [
                "bash",
                str(ROOT / "scripts/run_python.sh"),
                str(ROOT / "formal/prove.py"),
                "--tla",
                "--strict",
                "--model",
                "PeStateBlockValues_typo",
            ],
            cwd=ROOT,
            capture_output=True,
            text=True,
        )
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("matched 0 configs", res.stderr)

    def test_tri_oracle_rejects_counterexample_cfg_identical_to_safe_cfg(self) -> None:
        import shutil
        from scripts.check.verify_tla_tri_oracle import run_tri_oracle

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = Path(tmp)
            shutil.copytree(ROOT / "formal/tla", tmp_root / "formal/tla")
            shutil.copytree(ROOT / "tests/verification/fuzz", tmp_root / "tests/verification/fuzz",
                            ignore=shutil.ignore_patterns("target"))
            pe_dir = tmp_root / "formal/tla/pe"
            shutil.copyfile(
                pe_dir / "PeStateBlockValues.cfg",
                pe_dir / "PeStateBlockValues.stale-apply.counterexample.cfg",
            )
            rc, receipt = run_tri_oracle(tmp_root, ROOT / "build", live_tlc=False, strict=True)
            self.assertEqual(rc, 1)
            self.assertEqual(receipt["status"], "fail")
            self.assertTrue(
                any("identical to safe cfg" in err for err in receipt["errors"]),
                receipt["errors"],
            )

    def test_tri_oracle_missing_lean_oracles_never_false_green(self) -> None:
        from scripts.check.verify_tla_tri_oracle import run_tri_oracle

        with tempfile.TemporaryDirectory() as empty_dir:
            rc_non_strict, rec_ns = run_tri_oracle(
                ROOT, ROOT / "build", strict=False, oracle_bin_dir=Path(empty_dir)
            )
            self.assertEqual(rc_non_strict, 77)
            self.assertEqual(rec_ns["status"], "skip")

            rc_strict, rec_s = run_tri_oracle(
                ROOT, ROOT / "build", strict=True, oracle_bin_dir=Path(empty_dir)
            )
            self.assertEqual(rc_strict, 1)
            self.assertEqual(rec_s["status"], "fail")

    def test_tri_oracle_rejects_garbage_tla_cfg_and_comment_only_ce(self) -> None:
        from scripts.check.verify_tla_tri_oracle import run_tri_oracle

        for kind in ("garbage_tla", "garbage_cfg", "comment_only_ce"):
            with tempfile.TemporaryDirectory() as tmp:
                tmp_root = Path(tmp)
                shutil.copytree(ROOT / "formal/tla", tmp_root / "formal/tla")
                shutil.copytree(ROOT / "tests/verification/fuzz", tmp_root / "tests/verification/fuzz",
                                ignore=shutil.ignore_patterns("target"))
                pe_dir = tmp_root / "formal/tla/pe"
                if kind == "garbage_tla":
                    (pe_dir / "PeStateBlockValues.tla").write_text("not valid tla\n")
                elif kind == "garbage_cfg":
                    (pe_dir / "PeStateBlockValues.stale-apply.counterexample.cfg").write_text(
                        "GARBAGE DIRECTIVE foo\n"
                    )
                else:
                    safe_txt = (pe_dir / "PeStateBlockValues.cfg").read_text()
                    (pe_dir / "PeStateBlockValues.stale-apply.counterexample.cfg").write_text(
                        safe_txt + "\n\\* comment-only diff\n"
                    )
                rc, receipt = run_tri_oracle(
                    tmp_root, ROOT / "build", live_tlc=False, strict=True,
                    model_filter="PeStateBlockValues",
                )
                self.assertEqual(rc, 1, f"{kind} should fail: {receipt}")
                self.assertEqual(receipt["status"], "fail", kind)

    def test_prove_audit_axioms_rejects_duplicates_and_non_dxmt9(self) -> None:
        sys.path.insert(0, str(ROOT / "formal"))
        try:
            import prove
        finally:
            sys.path.remove(str(ROOT / "formal"))

        ok_dup, _ = prove._audit_axioms(
            "test",
            "'Dxmt9Foo.bar' depends on axioms: [propext]\n"
            "'Dxmt9Foo.bar' depends on axioms: [propext]\n",
            2,
        )
        self.assertFalse(ok_dup)
        ok_ext, _ = prove._audit_axioms(
            "test",
            "'Nat.add_comm' depends on axioms: [propext]\n",
            1,
        )
        self.assertFalse(ok_ext)
        ok_good, count = prove._audit_axioms(
            "test",
            "'Dxmt9Foo.a' depends on axioms: [propext]\n"
            "'Dxmt9Foo.b' does not depend on any axioms\n",
            2,
        )
        self.assertTrue(ok_good)
        self.assertEqual(count, 2)

    def test_binding_audit_rejects_if0_string_member_and_unbuilt_tu(self) -> None:
        import json

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "formal/lean/Dxmt9Semantics").mkdir(parents=True)
            (root / "formal/lean/Dxmt9Semantics/Real.lean").write_text(
                "namespace Dxmt9Semantics.Real\ndef helper : Nat := 1\nend Dxmt9Semantics.Real\n"
            )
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
            (root / "src/generated").mkdir(parents=True)
            (root / "src/generated/foo.generated.hpp").write_text(
                "#pragma once\n"
                "// @lean-extracted: Dxmt9Semantics.Real.helper\n"
                "[[nodiscard]] inline constexpr int deadA() noexcept { return 1; }\n"
                "[[nodiscard]] inline int deadPlain() noexcept { return 2; }\n"
                "[[nodiscard]] inline constexpr int liveAfterSep() noexcept { return 3; }\n"
            )
            (root / "src/built.cpp").write_text(
                '#include "generated/foo.generated.hpp"\n'
                "// @formal-binding: domain=rings lean=Dxmt9Semantics.Real tla=formal/tla/rings/Model.tla\n"
                "#if 0\n"
                "void f0() { deadA(); deadPlain(); }\n"
                "#endif\n"
                'const char* s = "deadA() deadPlain()";\n'
                "template <class T> void f1(T& o, T* p) { o.deadA(); p->deadPlain(); }\n"
                "int f_sep() { int x = 2'000'000'000; return x + liveAfterSep(); }\n"
            )
            (root / "src/orphan.cpp").write_text(
                '#include "generated/foo.generated.hpp"\n'
                "void f2() { (void)deadA(); (void)deadPlain(); }\n"
            )
            (root / "build").mkdir()
            (root / "build/compile_commands.json").write_text(
                json.dumps([
                    {
                        "directory": str(root / "build"),
                        "file": str(root / "src/built.cpp"),
                        "command": "c++ -c src/built.cpp",
                    }
                ])
            )
            (root / "formal/MANIFEST.toml").write_text(
                '[meta]\nschema = "dxmt9.formal-manifest.v1"\nlean_dir = "formal/lean"\n'
                'tla_dir = "formal/tla"\ntla_manifest = "formal/tla/MANIFEST.toml"\n'
                '[[lean_suite]]\nname = "sem"\nrequired_files = ["Dxmt9Semantics/Real.lean"]\n'
                '[[generated_header]]\nkey = "foo"\ntarget = "src/generated/foo.generated.hpp"\n'
                'domain = "rings"\nlean_module = "Dxmt9Semantics.Real"\nrequirements = []\n'
                '[[domain]]\nname = "rings"\nspec = "specs/s.md"\nrequirements = []\n'
                'lean_modules = ["Dxmt9Semantics.Real"]\ntla_domain = "rings"\n'
                'generated_headers = ["src/generated/foo.generated.hpp"]\n'
                'bound_sources = ["src/built.cpp"]\n'
                'verification_tests = []\ngpu_oracles = []\nexclusions = []\n'
            )
            errors = audit(root)
            self.assertTrue(any("::deadA has 0 callers in src/" in e for e in errors), errors)
            self.assertTrue(any("::deadPlain has 0 callers in src/" in e for e in errors), errors)
            self.assertFalse(any("::liveAfterSep" in e for e in errors), errors)

    def test_audit_tlaps_source_checks_omitted_axiom_and_comments(self) -> None:
        sys.path.insert(0, str(ROOT / "formal"))
        try:
            import prove
        finally:
            sys.path.remove(str(ROOT / "formal"))

        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "Sample_Proofs.tla"
            p.write_text(
                "---- MODULE Sample_Proofs ----\n"
                "\\* OMITTED and AXIOM Foo are ignored in line comments\n"
                "(* outer (* nested OMITTED *) AXIOM Bar still commented *)\n"
                "THEOREM Safe == TRUE\n"
                "  OBVIOUS\n"
                "====\n",
                encoding="utf-8",
            )
            self.assertEqual(prove._audit_tlaps_source(p, ["Safe"]), [])
            self.assertTrue(
                any("missing required theorem/lemma 'Other'" in e
                    for e in prove._audit_tlaps_source(p, ["Other"]))
            )

            p.write_text(
                "---- MODULE Sample_Proofs ----\n"
                "AXIOM BadAxiom == TRUE\n"
                "THEOREM Safe == TRUE\n"
                "  OMITTED\n"
                "====\n",
                encoding="utf-8",
            )
            errs = prove._audit_tlaps_source(p, ["Safe"])
            self.assertTrue(any("OMITTED" in e for e in errs), errs)
            self.assertTrue(any("AXIOM/ASSUMPTION" in e for e in errs), errs)

    def test_prove_tlaps_inventory_and_zero_match_filter(self) -> None:
        inv = subprocess.run(
            [
                "bash",
                str(ROOT / "scripts/run_python.sh"),
                str(ROOT / "formal/prove.py"),
                "--tlaps",
                "--inventory-only",
            ],
            cwd=ROOT,
            capture_output=True,
            text=True,
        )
        self.assertEqual(inv.returncode, 0, inv.stdout + inv.stderr)
        self.assertIn("7 proof modules", inv.stdout)

        typo = subprocess.run(
            [
                "bash",
                str(ROOT / "scripts/run_python.sh"),
                str(ROOT / "formal/prove.py"),
                "--tlaps",
                "--strict",
                "--model",
                "NonexistentModel_typo",
            ],
            cwd=ROOT,
            capture_output=True,
            text=True,
        )
        self.assertNotEqual(typo.returncode, 0)
        self.assertIn("matched 0", typo.stderr)


if __name__ == "__main__":
    unittest.main()
