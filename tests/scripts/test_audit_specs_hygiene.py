#!/usr/bin/env python3
"""Unit tests for ADR decision-log and gap-hygiene checks in audit_specs_hygiene.py."""

from __future__ import annotations

import sys
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "scripts" / "check"))

import audit_specs_hygiene as audit  # noqa: E402


def _make_doc(doc_type: str, body: str) -> str:
    return (
        f'---\ntype: "{doc_type}"\ntitle: "Test"\ndescription: "Test doc"\ntags: [specs]\n---\n\n'
        + body
    )


class TestAuditSpecsHygiene(unittest.TestCase):
    def test_log_header_only_passes(self) -> None:
        doc = _make_doc("Spec Log", "# Test Log\n\nAppend accepted decisions only.\n")
        self.assertEqual(audit.audit_log_file("specs/d3d9/log.md", doc), [])

    def test_log_valid_chronological_entries_pass(self) -> None:
        doc = _make_doc(
            "Spec Log",
            "# Test Log\n\n"
            "## [2026-08-25] decision | First decision\n\n"
            "- Context: Initial constraint.\n"
            "- Decision: Choose A.\n"
            "- Consequences: Keeps B decoupled.\n\n"
            "## [2026-12-10] decision | Second decision\n\n"
            "- Context: Upstream change.\n"
            "- Decision: Switch to C.\n"
            "- Consequences: Drops legacy A.\n"
            "- Supersedes: 2026-08-25 decision\n",
        )
        self.assertEqual(audit.audit_log_file("specs/winemetal/log.md", doc), [])

    def test_log_rejects_non_adr_heading(self) -> None:
        doc = _make_doc("Spec Log", "# Test Log\n\n## 2026-07-08\n\n- Added log.\n")
        errors = audit.audit_log_file("specs/d3d9/log.md", doc)
        self.assertTrue(any("ADR heading must match" in e for e in errors))

    def test_log_rejects_descending_dates(self) -> None:
        doc = _make_doc(
            "Spec Log",
            "# Test Log\n\n"
            "## [2026-12-10] decision | Newer first\n\n"
            "- Context: c1\n- Decision: d1\n- Consequences: q1\n\n"
            "## [2026-08-25] decision | Older second\n\n"
            "- Context: c2\n- Decision: d2\n- Consequences: q2\n",
        )
        errors = audit.audit_log_file("specs/backend/log.md", doc)
        self.assertTrue(any("precedes earlier" in e for e in errors))

    def test_log_rejects_missing_or_empty_required_fields(self) -> None:
        doc = _make_doc(
            "Spec Log",
            "# Test Log\n\n"
            "## [2026-12-10] decision | Incomplete\n\n"
            "- Context: c1\n"
            "- Decision:\n",
        )
        errors = audit.audit_log_file("specs/backend/log.md", doc)
        self.assertTrue(any("- Decision:" in e for e in errors))
        self.assertTrue(any("- Consequences:" in e for e in errors))

    def test_log_rejects_stray_bullet_before_heading(self) -> None:
        doc = _make_doc("Spec Log", "# Test Log\n\n- Stray diary line.\n")
        errors = audit.audit_log_file("specs/configuration/log.md", doc)
        self.assertTrue(any("stray bullet" in e for e in errors))

    def test_gap_allows_active_short_rows(self) -> None:
        doc = _make_doc(
            "Spec Gap",
            "# Gaps\n\n"
            "| Area | Status | Missing work | Requirements |\n"
            "|---|---|---|---|\n"
            "| Foo | partial | Add X | `R-BACK-1` |\n"
            "| Bar | not started | Add Y | `R-BACK-2` |\n"
            "| Baz | ongoing | Keep aligned | `R-BACK-3` |\n"
            "| Qux | implemented (bounded) | Wild breadth | `R-VERIF-1` |\n",
        )
        self.assertEqual(audit.audit_gap_file("specs/backend/gap.md", doc), [])

    def test_gap_warns_on_long_row_and_closed_status(self) -> None:
        long_cell = "x" * 510
        doc = _make_doc(
            "Spec Gap",
            "# Gaps\n\n"
            "| Area | Status | Missing work |\n"
            "|---|---|---|\n"
            "| A | ✅ | Done |\n"
            "| B | implemented | Done |\n"
            f"| C | partial | {long_cell} |\n",
        )
        warnings = audit.audit_gap_file("specs/d3d9/gap.md", doc)
        self.assertEqual(len(warnings), 3)
        self.assertTrue(any("closed status '✅'" in w for w in warnings))
        self.assertTrue(any("closed status 'implemented'" in w for w in warnings))
        self.assertTrue(any("exceeds 500 chars" in w for w in warnings))

    def test_gap_skips_closed_status_for_root_index_and_generated_inventory(self) -> None:
        idx_doc = _make_doc(
            "Spec Gap Index",
            "# Overview\n\n| Domain | Status |\n|---|---|\n| X | ✅ |\n",
        )
        self.assertEqual(audit.audit_gap_file("specs/gap.md", idx_doc), [])
        gen_doc = "| Entry | Status |\n|---|---|\n| test | ✅ |\n" + "| y | " + ("z" * 520) + " |\n"
        self.assertEqual(audit.audit_gap_file("specs/tests/gap_d3d9_wine_test.md", gen_doc), [])


if __name__ == "__main__":
    raise SystemExit(unittest.main())
