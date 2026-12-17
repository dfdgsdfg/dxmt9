"""Offline tests for the joined per-frame present/work analyzer."""

from __future__ import annotations

import json
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from scripts.perf import analyze_present_work as analyzer  # noqa: E402


class PresentWorkAnalyzerTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.host = self.root / "dxmt9.log"
        self.producer = self.root / "run_dxmt9.log"
        self.first = 10
        self.last = 14
        self.walls = ["10.000", "16.667", "20.000", "50.000", "15.000"]
        self.write_logs()

    @staticmethod
    def work_values(index: int) -> dict[str, int]:
        return {
            "chunks": index,
            "dequeue_ns": 100 + index,
            "encode_ns": 200 + index,
            "final_closes": [0, 0, 1, 0, 2][index],
            "deferred_flushes": index % 2,
            "timeout_flushes": 1 if index == 3 else 0,
            "ring_slow": 2 if index == 4 else (1 if index == 1 else 0),
            "ring_wraps": index + 1,
            "ring_grows": 0,
            "ring_ns": 300 + index,
            "allocator_waits": index % 3,
            "allocator_ns": 400 + index,
            "flat_upload_bytes": 1024 * index,
            "flat_shadow_bytes": 512 * index,
        }

    @staticmethod
    def producer_values(index: int) -> dict[str, int]:
        return {
            "sync_ns": 1000 + index,
            "pace_ns": 2000 + index,
            "slot_wait_ns": 3000 + index,
            "const_fallbacks": 1 if index == 2 else 0,
            "const_bytes": 64 * index,
            "indexed_fallbacks": 1 if index == 2 else 0,
            "pace_calls": 1,
            "slot_waits": 1,
        }

    @staticmethod
    def work_queue_values(index: int) -> dict[str, int]:
        return {
            "dq_calls": 5 if index == 3 else 4,
            "dq_ready": 1,
            "dq_direct": 2,
            "dq_flush_requests": 1,
            "dq_ingests": 3,
            "dq_spins": 1,
            "dq_idle_waits": 2,
            "dq_deferred_waits": 1,
            "dq_retry_waits": 1,
            "dq_notifies": 1 if index == 3 else 2,
            "dq_cv_timeouts": 1,
            "dq_ready_ns": 10,
            "dq_ingest_ns": 20,
            "dq_spin_ns": 30,
            "dq_lock_ns": 40,
            "dq_idle_ns": 50,
            "dq_deferred_ns": 60,
            "dq_retry_ns": 70,
            "dq_to_notify_ns": 10 if index == 3 else 20,
            "dq_after_notify_ns": 30,
            "dq_cv_timeout_ns": 60,
            "lookahead_ingests": 1,
            "lookahead_ingest_ns": 500 + index,
        }

    @staticmethod
    def producer_queue_values(index: int) -> dict[str, int]:
        return {
            "publish_calls": 2,
            "publish_gaps": 1 if index == 3 else 2,
            "publish_first_ns": 0 if index == 3 else 20,
            "publish_rest_ns": 80,
            "publish_max_ns": 80,
            "publish_scene_samples": int(index < 3),
            "publish_tail_ns": 3 if index < 3 else 0,
            "publish_to_scene_ns": 5 if index < 3 else 0,
            "publish_fallbacks": 1 if index == 4 else 0,
            "wake_calls": 2,
            "wake_ns": 25 + index,
        }

    @staticmethod
    def tokens(values: dict[str, object]) -> str:
        return " ".join(f"{key}={value}" for key, value in values.items())

    def host_row(self, index: int, *, wall: str | None = None,
                 overrides: dict[str, object] | None = None) -> str:
        values: dict[str, object] = {
            "frame": self.first + index,
            "wall_ms": wall if wall is not None else self.walls[index],
            "command_buffers": [1, 1, 2, 2, 1][index],
            "draw_calls": 100 + index,
            "present_encoded": 1,
            "present_acquire_wait_ms": f"{index}.250",
            "gpu_command_buffer_errors": 0,
            "fps": "60.000",
        }
        values.update(overrides or {})
        return f"[dxmt9-perf-frame {self.tokens(values)}]"

    def work_row(self, index: int, *, queue_extension: bool = False,
                 overrides: dict[str, object] | None = None) -> str:
        work = self.work_values(index)
        if queue_extension:
            work.update(self.work_queue_values(index))
            work.update(dequeue_ns=1000 + index, chunks=min(index, 3))
        values: dict[str, object] = {"frame": self.first + index, **work, "extra": "ok"}
        values.update(overrides or {})
        return f"[dxmt9-perf-work {self.tokens(values)}]"

    def producer_row(self, index: int, *, queue_extension: bool = False,
                     overrides: dict[str, object] | None = None) -> str:
        values: dict[str, object] = {
            "frame": self.first + index,
            **self.producer_values(index),
            "sync_calls": index,
        }
        if queue_extension:
            values.update(self.producer_queue_values(index))
        values.update(overrides or {})
        return f"[2026-12-16 00:00:00] [dxmt9-device] info: producer_frame {self.tokens(values)}"

    def write_logs(self, *, host_rows: list[str] | None = None,
                   work_rows: list[str] | None = None,
                   producer_rows: list[str] | None = None,
                   queue_extension: bool = False) -> None:
        host_lines = host_rows or [self.host_row(i) for i in range(5)]
        work_lines = work_rows or [self.work_row(i, queue_extension=queue_extension) for i in range(5)]
        producer_lines = producer_rows or [
            self.producer_row(i, queue_extension=queue_extension) for i in range(5)
        ]
        self.host.write_text("prefix line\n" + "\n".join(host_lines + work_lines) + "\n")
        self.producer.write_text("producer startup\n" + "\n".join(producer_lines) + "\n")

    def test_analyzes_joined_cohorts_metrics_groups_and_worst_ordinals(self):
        report = analyzer.analyze(self.host, self.producer, self.first, self.last)
        self.assertEqual(report["schema"], "dxmt9.present_work_analysis.v1")
        self.assertNotIn("rows", report)
        self.assertEqual(report["ordinal_window"], {"first": 10, "last": 14, "sample_count": 5})

        all_rows = report["cohorts"]["all"]
        self.assertEqual(all_rows["wall_ms"], {
            "sample_count": 5,
            "median": 16.667,
            "p95": 50.0,
            "p99": 50.0,
            "max": 50.0,
            "mean": 22.3334,
            "sum": 111.667,
        })
        self.assertEqual(all_rows["metrics"]["chunks"], {
            "sample_count": 5, "nonzero_count": 4, "mean": 2.0, "total": 10, "max": 4,
        })
        self.assertEqual(all_rows["metrics"]["sync_ns"]["total"], 5010)
        self.assertEqual([row["ordinal"] for row in all_rows["worst_frames_by_wall_ms"]],
                         [13, 12, 11, 14, 10])

        self.assertEqual(report["cohorts"]["over_1000_over_60_ms"]["sample_count"], 3)
        self.assertEqual(report["cohorts"]["remaining"]["sample_count"], 2)
        self.assertEqual(report["cohorts"]["slowest_5_percent"]["sample_count"], 1)
        self.assertEqual(report["cohorts"]["fastest_95_percent"]["sample_count"], 4)
        self.assertEqual(
            report["cohorts"]["slowest_5_percent"]["worst_frames_by_wall_ms"][0]["ordinal"], 13
        )
        self.assertEqual(report["grouped_wall_ms"]["command_buffers"]["1"]["sample_count"], 3)
        self.assertEqual(report["grouped_wall_ms"]["final_closes"]["2"]["max"], 15.0)
        self.assertEqual(report["grouped_wall_ms"]["ring_slow"]["2"]["sample_count"], 1)
        self.assertNotIn("dq_calls", all_rows["metrics"])
        self.assertNotIn("valid_gap_chain_coverage", all_rows)

    def test_work_rows_can_appear_in_either_log_but_must_join_once(self):
        self.host.write_text("\n".join(self.host_row(i) for i in range(5)) + "\n")
        self.producer.write_text("\n".join(
            [*(self.work_row(i) for i in range(5)), *(self.producer_row(i) for i in range(5))]
        ) + "\n")
        report = analyzer.analyze(self.host, self.producer, self.first, self.last)
        self.assertEqual(report["ordinal_window"]["sample_count"], 5)

    def test_rejects_missing_or_duplicate_rows_in_any_log(self):
        host_rows = [self.host_row(i) for i in range(5)]
        work_rows = [self.work_row(i) for i in range(5)]
        producer_rows = [self.producer_row(i) for i in range(5)]
        variants = (
            (host_rows[:-1], work_rows, producer_rows, "perf-frame"),
            (host_rows, work_rows[:-1], producer_rows, "perf-work"),
            (host_rows, work_rows, producer_rows[:-1], "producer-frame"),
            (host_rows + [host_rows[0]], work_rows, producer_rows, "duplicate perf-frame"),
            (host_rows, work_rows + [work_rows[1]], producer_rows, "duplicate perf-work"),
            (host_rows, work_rows, producer_rows + [producer_rows[2]], "duplicate producer-frame"),
        )
        for h, w, p, message in variants:
            with self.subTest(message=message):
                self.write_logs(host_rows=h, work_rows=w, producer_rows=p)
                with self.assertRaisesRegex(analyzer.PresentWorkError, message):
                    analyzer.analyze(self.host, self.producer, self.first, self.last)

    def test_rejects_invalid_required_unsigned_and_interval_values(self):
        cases = (
            ("work", {"chunks": "-1"}, "unsigned decimal integer"),
            ("work", {"ring_ns": "1.5"}, "unsigned decimal integer"),
            ("work", {"flat_upload_bytes": str(1 << 64)}, "exceeds uint64"),
            ("producer", {"pace_ns": "1x"}, "unsigned decimal integer"),
            ("producer", {"indexed_fallbacks": 2}, "indexed fallbacks exceed"),
            ("host", {"command_buffers": "-1"}, "unsigned decimal integer"),
            ("host", {"wall_ms": "NaN"}, "nonnegative decimal"),
            ("host", {"wall_ms": "0"}, "wall_ms must be positive"),
            ("host", {"present_acquire_wait_ms": "-0.1"}, "nonnegative decimal"),
            ("host", {"present_encoded": 0}, "present_encoded must equal 1"),
            ("host", {"gpu_command_buffer_errors": 1}, "gpu_command_buffer_errors must be 0"),
        )
        for source, overrides, message in cases:
            with self.subTest(source=source, overrides=overrides):
                host_rows = [self.host_row(i) for i in range(5)]
                work_rows = [self.work_row(i) for i in range(5)]
                producer_rows = [self.producer_row(i) for i in range(5)]
                if source == "host":
                    host_rows[0] = self.host_row(0, overrides=overrides)
                elif source == "work":
                    work_rows[0] = self.work_row(0, overrides=overrides)
                else:
                    producer_rows[0] = self.producer_row(0, overrides=overrides)
                self.write_logs(host_rows=host_rows, work_rows=work_rows, producer_rows=producer_rows)
                with self.assertRaisesRegex(analyzer.PresentWorkError, message):
                    analyzer.analyze(self.host, self.producer, self.first, self.last)

    def test_rejects_missing_required_fields_duplicate_fields_and_invalid_window(self):
        host_rows = [self.host_row(i) for i in range(5)]
        host_rows[0] = "[dxmt9-perf-frame frame=10 wall_ms=1.0]"
        self.write_logs(host_rows=host_rows)
        with self.assertRaisesRegex(analyzer.PresentWorkError, "missing required field"):
            analyzer.analyze(self.host, self.producer, self.first, self.last)

        host_rows = [self.host_row(i) for i in range(5)]
        host_rows[0] = host_rows[0].replace("draw_calls=100", "draw_calls=100 draw_calls=101")
        self.write_logs(host_rows=host_rows)
        with self.assertRaisesRegex(analyzer.PresentWorkError, "duplicate field"):
            analyzer.analyze(self.host, self.producer, self.first, self.last)

        with self.assertRaisesRegex(analyzer.PresentWorkError, "invalid ordinal window"):
            analyzer.analyze(self.host, self.producer, 11, 10)

    def test_unsorted_producer_order_and_mirrored_pe_log(self):
        # Wine can also mirror PE info lines to host stderr. Only the PE file
        # owns these rows. Delivery order across threads does not define a join.
        self.write_logs(producer_rows=[self.producer_row(i) for i in (4, 2, 0, 3, 1)])
        with self.host.open("a") as stream:
            stream.write(self.producer.read_text())
        report = analyzer.analyze(self.host, self.producer, self.first, self.last)
        slowest = report["cohorts"]["slowest_5_percent"]["worst_frames_by_wall_ms"][0]
        self.assertEqual(slowest["ordinal"], 13)
        self.assertEqual(slowest["metrics"]["sync_ns"], 1003)
        self.assertEqual(report["cohorts"]["all"]["metrics"]["indexed_fallbacks"]["total"], 1)

    def test_queue_extension_decomposes_per_ordinal_and_reports_gap_coverage(self):
        self.write_logs(queue_extension=True)
        report = analyzer.analyze(self.host, self.producer, self.first, self.last)
        self.assertEqual(report["schema"], "dxmt9.present_work_analysis.v2")
        all_rows = report["cohorts"]["all"]
        self.assertEqual(all_rows["metrics"]["dq_other_ns"]["total"], 3610)
        self.assertEqual(all_rows["metrics"]["dq_unattributed_cv_waits"]["total"], 1)
        self.assertEqual(all_rows["metrics"]["dq_unattributed_cv_ns"]["total"], 10)
        self.assertEqual(all_rows["metrics"]["publish_interval_ns"]["sample_count"], 3)
        self.assertEqual(all_rows["metrics"]["publish_interval_ns"]["total"], 300)
        self.assertEqual(all_rows["metrics"]["publish_first_ns"]["sample_count"], 4)
        self.assertEqual(all_rows["metrics"]["publish_tail_ns"]["mean"], 3)
        self.assertEqual(all_rows["metrics"]["publish_to_scene_ns"]["mean"], 5)
        self.assertEqual(all_rows["metrics"]["publish_scene_to_first_ns"]["mean"], 12)
        self.assertEqual(all_rows["metrics"]["publish_scene_to_first_ns"]["sample_count"], 3)
        uncovered = all_rows["worst_frames_by_wall_ms"][0]["metrics"]
        self.assertIsNone(uncovered["publish_interval_ns"])
        self.assertIsNone(uncovered["publish_first_ns"])
        self.assertIsNone(uncovered["publish_scene_to_first_ns"])
        self.assertEqual(all_rows["metrics"]["lookahead_ingest_ns"]["total"], 2510)
        self.assertEqual(all_rows["metrics"]["publish_calls"]["total"], 10)
        self.assertEqual(all_rows["metrics"]["dq_calls"]["total"], 21)
        coverage = all_rows["valid_gap_chain_coverage"]
        self.assertEqual(coverage["selected_frame_count"], 5)
        self.assertEqual(coverage["fully_covered_frame_count"], 3)
        self.assertEqual(coverage["uncovered_frame_count"], 2)
        self.assertEqual(coverage["coverage_fraction"], 0.6)
        self.assertEqual(coverage["first_uncovered_samples"], [
            {"ordinal": 13, "reasons": ["missing_publish_gaps"]},
            {"ordinal": 14, "reasons": ["publish_fallbacks"]},
        ])
        self.assertFalse(coverage["missing_gap_intervals_inferred"])
        self.assertEqual(report["cohorts"]["fastest_95_percent"]["sample_count"], 4)

    def test_tied_wall_intervals_partition_the_selected_ordinals_once(self):
        self.walls = ["10.000"] * 5
        self.write_logs(queue_extension=True)
        cohorts = analyzer.analyze(self.host, self.producer, self.first, self.last)["cohorts"]
        slow = cohorts["slowest_5_percent"]
        fast = cohorts["fastest_95_percent"]
        self.assertEqual([row["ordinal"] for row in slow["worst_frames_by_wall_ms"]], [10])
        self.assertEqual([row["ordinal"] for row in fast["worst_frames_by_wall_ms"]], [11, 12, 13, 14])
        for key in ("draw_calls", "wake_ns", "publish_interval_ns"):
            self.assertEqual(slow["metrics"][key]["total"] + fast["metrics"][key]["total"],
                             cohorts["all"]["metrics"][key]["total"])

    def test_missing_scene_and_zero_duration_are_distinct(self):
        producer_rows = [self.producer_row(0, queue_extension=True, overrides={
            "publish_scene_samples": 0, "publish_tail_ns": 0, "publish_to_scene_ns": 0,
        }), self.producer_row(1, queue_extension=True, overrides={
            "publish_first_ns": 0, "publish_tail_ns": 0, "publish_to_scene_ns": 0,
        })]
        self.write_logs(queue_extension=True, producer_rows=producer_rows)
        rows = analyzer._join_rows(self.host, self.producer, 10, 11)
        self.assertEqual(rows[0]["metrics"]["publish_interval_ns"], 100)
        self.assertIsNone(rows[0]["metrics"]["publish_tail_ns"])
        self.assertIsNone(rows[0]["metrics"]["publish_scene_to_first_ns"])
        self.assertEqual(rows[1]["metrics"]["publish_scene_to_first_ns"], 0)

    def test_queue_extension_requires_complete_paired_fields_on_every_selected_ordinal(self):
        host_rows = [self.host_row(i) for i in range(5)]
        work_rows = [self.work_row(i, queue_extension=True) for i in range(5)]
        producer_rows = [self.producer_row(i, queue_extension=True) for i in range(5)]

        broken_work = work_rows.copy()
        broken_work[0] = broken_work[0].replace("dq_ready=1 ", "")
        self.write_logs(host_rows=host_rows, work_rows=broken_work, producer_rows=producer_rows)
        with self.assertRaisesRegex(analyzer.PresentWorkError, "partial WORK queue extension"):
            analyzer.analyze(self.host, self.producer, self.first, self.last)

        broken_producer = producer_rows.copy()
        broken_producer[0] = broken_producer[0].replace("publish_gaps=2 ", "")
        self.write_logs(host_rows=host_rows, work_rows=work_rows, producer_rows=broken_producer)
        with self.assertRaisesRegex(analyzer.PresentWorkError, "partial PRODUCER queue extension"):
            analyzer.analyze(self.host, self.producer, self.first, self.last)

        self.write_logs(host_rows=host_rows, work_rows=work_rows,
                        producer_rows=[self.producer_row(i) for i in range(5)])
        with self.assertRaisesRegex(analyzer.PresentWorkError, "present in both"):
            analyzer.analyze(self.host, self.producer, self.first, self.last)

        mixed_work = work_rows.copy()
        mixed_producer = producer_rows.copy()
        mixed_work[0] = self.work_row(0)
        mixed_producer[0] = self.producer_row(0)
        self.write_logs(host_rows=host_rows, work_rows=mixed_work, producer_rows=mixed_producer)
        with self.assertRaisesRegex(analyzer.PresentWorkError, "mixed v1/v2"):
            analyzer.analyze(self.host, self.producer, self.first, self.last)

    def test_queue_extension_rejects_invalid_counts_and_timing_partitions(self):
        cases = (
            ("work", {"dq_calls": 99}, "dq_calls="),
            ("work", {"chunks": 4}, "chunks exceed"),
            ("work", {"dq_direct": 4, "dq_calls": 6}, "dq_direct exceeds dq_ingests"),
            ("work", {"dq_notifies": 4}, "notify and timeout counts exceed"),
            ("work", {"dequeue_ns": 100}, "exclusive dequeue timing parts"),
            ("work", {"dq_cv_timeout_ns": 1000}, "disjoint CV timing subsets"),
            ("work", {"dq_cv_timeout_ns": 61, "dq_to_notify_ns": 19}, "exceed deferred wait time"),
            ("work", {"dq_cv_timeout_ns": 1}, "no dq_unattributed_cv_waits"),
            ("work", {"dq_spins": 0}, "no dq_spins"),
            ("producer", {"publish_gaps": 3}, "publish_gaps exceeds publish_calls"),
            ("producer", {"publish_gaps": 0}, "scene bracket"),
            ("producer", {"publish_scene_samples": 2}, "scene bracket"),
            ("producer", {"publish_scene_samples": 0}, "scene bracket"),
            ("producer", {"publish_to_scene_ns": 18}, "scene bracket"),
            ("producer", {"publish_max_ns": 70}, "inconsistent publication gap totals"),
            ("producer", {"wake_calls": 3}, "wake_calls exceeds publish_calls"),
            ("producer", {"publish_max_ns": 10}, "publish_max_ns must be within"),
            ("producer", {"publish_max_ns": 101}, "publish_max_ns must be within"),
            ("producer", {"wake_ns": "not-a-number"}, "unsigned decimal integer"),
        )
        for source, overrides, message in cases:
            with self.subTest(source=source, overrides=overrides):
                work_rows = [self.work_row(i, queue_extension=True) for i in range(5)]
                producer_rows = [self.producer_row(i, queue_extension=True) for i in range(5)]
                if source == "work":
                    work_rows[0] = self.work_row(0, queue_extension=True, overrides=overrides)
                else:
                    producer_rows[0] = self.producer_row(0, queue_extension=True, overrides=overrides)
                self.write_logs(work_rows=work_rows, producer_rows=producer_rows)
                with self.assertRaisesRegex(analyzer.PresentWorkError, message):
                    analyzer.analyze(self.host, self.producer, self.first, self.last)

    def test_queue_extension_has_no_pe_worker_count_equality_assumption(self):
        self.write_logs(queue_extension=True)
        report = analyzer.analyze(self.host, self.producer, self.first, self.last)
        first_frame = report["cohorts"]["all"]["worst_frames_by_wall_ms"][-1]
        self.assertEqual(first_frame["metrics"]["dq_calls"], 4)
        self.assertEqual(first_frame["metrics"]["publish_calls"], 2)

    def test_empty_v2_cohorts_do_not_invent_extension_metric_zeros(self):
        self.walls = ["20.000"] * 5
        self.write_logs(queue_extension=True)
        report = analyzer.analyze(self.host, self.producer, self.first, self.last)
        metrics = report["cohorts"]["remaining"]["metrics"]
        self.assertEqual(metrics["dq_calls"]["sample_count"], 0)
        self.assertIsNone(metrics["dq_calls"]["mean"])
        self.assertIsNone(metrics["dq_calls"]["total"])
        self.assertIsNone(metrics["dq_calls"]["max"])

    def test_private_join_helper_keeps_list_return_contract(self):
        self.assertIsInstance(
            analyzer._join_rows(self.host, self.producer, self.first, self.last), list
        )

    def test_cli_writes_machine_readable_json(self):
        output = self.root / "nested" / "report.json"
        status = analyzer.main([
            "--host", str(self.host), "--producer", str(self.producer),
            "--first", str(self.first), "--last", str(self.last), "--out", str(output),
        ])
        self.assertEqual(status, 0)
        self.assertEqual(json.loads(output.read_text())["schema"], "dxmt9.present_work_analysis.v1")

    def test_cli_defaults_to_the_requested_ordinal_window(self):
        args = analyzer.make_parser().parse_args([
            "--host", str(self.host), "--producer", str(self.producer), "--out", "report.json",
        ])
        self.assertEqual((args.first, args.last), (13861, 17880))

    def test_cli_can_export_joined_rows_in_ordinal_order_with_missing_markers(self):
        self.write_logs(queue_extension=True, producer_rows=[
            self.producer_row(i, queue_extension=True) for i in reversed(range(5))
        ])
        output = self.root / "report.json"
        status = analyzer.main([
            "--host", str(self.host), "--producer", str(self.producer),
            "--first", "11", "--last", "14", "--include-rows", "--out", str(output),
        ])
        self.assertEqual(status, 0)
        rows = json.loads(output.read_text())["rows"]
        self.assertEqual([row["ordinal"] for row in rows], [11, 12, 13, 14])
        self.assertEqual(rows[0]["metrics"]["wall_ms"], 16.667)
        self.assertEqual(rows[0]["metrics"]["publish_scene_to_first_ns"], 12)
        self.assertEqual(rows[2]["metrics"]["dq_unattributed_cv_ns"], 10)
        self.assertIsNone(rows[2]["metrics"]["publish_interval_ns"])
        self.assertIsNone(rows[3]["metrics"]["publish_to_scene_ns"])


if __name__ == "__main__":
    unittest.main()
