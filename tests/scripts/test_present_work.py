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

    def work_row(self, index: int, *, overrides: dict[str, object] | None = None) -> str:
        values: dict[str, object] = {"frame": self.first + index, **self.work_values(index), "extra": "ok"}
        values.update(overrides or {})
        return f"[dxmt9-perf-work {self.tokens(values)}]"

    def producer_row(self, index: int, *, overrides: dict[str, object] | None = None) -> str:
        values: dict[str, object] = {
            "frame": self.first + index,
            **self.producer_values(index),
            "sync_calls": index,
        }
        values.update(overrides or {})
        return f"[2026-12-16 00:00:00] [dxmt9-device] info: producer_frame {self.tokens(values)}"

    def write_logs(self, *, host_rows: list[str] | None = None,
                   work_rows: list[str] | None = None,
                   producer_rows: list[str] | None = None) -> None:
        host_lines = host_rows or [self.host_row(i) for i in range(5)]
        work_lines = work_rows or [self.work_row(i) for i in range(5)]
        producer_lines = producer_rows or [self.producer_row(i) for i in range(5)]
        self.host.write_text("prefix line\n" + "\n".join(host_lines + work_lines) + "\n")
        self.producer.write_text("producer startup\n" + "\n".join(producer_lines) + "\n")

    def test_analyzes_joined_cohorts_metrics_groups_and_worst_ordinals(self):
        report = analyzer.analyze(self.host, self.producer, self.first, self.last)
        self.assertEqual(report["schema"], "dxmt9.present_work_analysis.v1")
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
        self.assertEqual(
            report["cohorts"]["slowest_5_percent"]["worst_frames_by_wall_ms"][0]["ordinal"], 13
        )
        self.assertEqual(report["grouped_wall_ms"]["command_buffers"]["1"]["sample_count"], 3)
        self.assertEqual(report["grouped_wall_ms"]["final_closes"]["2"]["max"], 15.0)
        self.assertEqual(report["grouped_wall_ms"]["ring_slow"]["2"]["sample_count"], 1)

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


if __name__ == "__main__":
    unittest.main()
