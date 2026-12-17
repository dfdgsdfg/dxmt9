#!/usr/bin/env python3
"""Join per-frame present, encoder-work, and PE producer timing rows offline."""

from __future__ import annotations

import argparse
import json
import math
import re
import statistics
import sys
from collections import defaultdict
from decimal import Decimal, InvalidOperation
from pathlib import Path
from typing import Any


UINT64_MAX = (1 << 64) - 1
FRAME_INTERVAL_MS = Decimal(1000) / Decimal(60)

HOST_FIELDS = {
    "command_buffers": "uint",
    "draw_calls": "uint",
    "present_encoded": "uint",
    "present_acquire_wait_ms": "decimal",
    "gpu_command_buffer_errors": "uint",
    "wall_ms": "decimal",
}
WORK_FIELDS = (
    "chunks",
    "dequeue_ns",
    "encode_ns",
    "final_closes",
    "deferred_flushes",
    "timeout_flushes",
    "ring_slow",
    "ring_wraps",
    "ring_grows",
    "ring_ns",
    "allocator_waits",
    "allocator_ns",
    "flat_upload_bytes",
    "flat_shadow_bytes",
)
PRODUCER_FIELDS = (
    "sync_ns",
    "pace_ns",
    "slot_wait_ns",
    "const_fallbacks",
    "const_bytes",
    "sync_calls",
    "pace_calls",
    "slot_waits",
    "indexed_fallbacks",
)
METRIC_NAMES = tuple(HOST_FIELDS) + WORK_FIELDS + PRODUCER_FIELDS
WORK_QUEUE_FIELDS = (
    "dq_calls",
    "dq_ready",
    "dq_direct",
    "dq_flush_requests",
    "dq_ingests",
    "dq_spins",
    "dq_idle_waits",
    "dq_deferred_waits",
    "dq_retry_waits",
    "dq_notifies",
    "dq_cv_timeouts",
    "dq_ready_ns",
    "dq_ingest_ns",
    "dq_spin_ns",
    "dq_lock_ns",
    "dq_idle_ns",
    "dq_deferred_ns",
    "dq_retry_ns",
    "dq_to_notify_ns",
    "dq_after_notify_ns",
    "dq_cv_timeout_ns",
    "lookahead_ingests",
    "lookahead_ingest_ns",
)
PRODUCER_QUEUE_FIELDS = (
    "publish_calls",
    "publish_gaps",
    "publish_first_ns",
    "publish_rest_ns",
    "publish_max_ns",
    "publish_scene_samples",
    "publish_tail_ns",
    "publish_to_scene_ns",
    "publish_fallbacks",
    "wake_calls",
    "wake_ns",
)

DEQUEUE_PHASES = (
    "dq_ready_ns", "dq_ingest_ns", "dq_spin_ns", "dq_lock_ns",
    "dq_idle_ns", "dq_deferred_ns", "dq_retry_ns",
)
DERIVED_QUEUE_FIELDS = (
    "dq_other_ns", "dq_unattributed_cv_ns", "dq_unattributed_cv_waits",
    "publish_interval_ns", "publish_scene_to_first_ns",
)
QUEUE_METRICS = WORK_QUEUE_FIELDS + PRODUCER_QUEUE_FIELDS + DERIVED_QUEUE_FIELDS

HOST_ROW_RE = re.compile(r"\[dxmt9-perf-frame\s+([^\]]+)\]")
WORK_ROW_RE = re.compile(r"\[dxmt9-perf-work\s+([^\]]+)\]")
PRODUCER_ROW_RE = re.compile(r"\[dxmt9-device\]\s+info:\s+producer_frame\s+([^\r\n]+)")
KEY_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
UINT_RE = re.compile(r"^[0-9]+$")
DECIMAL_RE = re.compile(r"^(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)$")


class PresentWorkError(ValueError):
    """Input logs do not provide a complete, well-formed ordinal join."""


def _parse_uint(value: str, *, label: str) -> int:
    if not UINT_RE.fullmatch(value):
        raise PresentWorkError(f"{label}: expected an unsigned decimal integer, got {value!r}")
    number = int(value, 10)
    if number > UINT64_MAX:
        raise PresentWorkError(f"{label}: value exceeds uint64: {value!r}")
    return number


def _parse_decimal(value: str, *, label: str) -> Decimal:
    if not DECIMAL_RE.fullmatch(value):
        raise PresentWorkError(f"{label}: expected a nonnegative decimal number, got {value!r}")
    try:
        number = Decimal(value)
    except InvalidOperation as exc:
        raise PresentWorkError(f"{label}: invalid decimal number {value!r}") from exc
    if not number.is_finite():
        raise PresentWorkError(f"{label}: value must be finite")
    if not math.isfinite(float(number)):
        raise PresentWorkError(f"{label}: value is too large for JSON numeric output")
    return number


def _parse_row(payload: str, *, path: Path, line_number: int,
               required_fields: dict[str, str],
               optional_uint_fields: tuple[str, ...] = ()) -> dict[str, int | Decimal]:
    fields: dict[str, str] = {}
    for token in payload.split():
        if "=" not in token:
            raise PresentWorkError(f"{path}:{line_number}: malformed field token {token!r}")
        key, value = token.split("=", 1)
        if not KEY_RE.fullmatch(key) or not value:
            raise PresentWorkError(f"{path}:{line_number}: malformed field token {token!r}")
        if key in fields:
            raise PresentWorkError(f"{path}:{line_number}: duplicate field {key!r}")
        fields[key] = value

    parsed: dict[str, int | Decimal] = {}
    for key, kind in required_fields.items():
        if key not in fields:
            raise PresentWorkError(f"{path}:{line_number}: missing required field {key!r}")
        label = f"{path}:{line_number}:{key}"
        if kind == "uint":
            parsed[key] = _parse_uint(fields[key], label=label)
        else:
            parsed[key] = _parse_decimal(fields[key], label=label)
    for key in optional_uint_fields:
        if key in fields:
            parsed[key] = _parse_uint(fields[key], label=f"{path}:{line_number}:{key}")
    if "frame" not in fields:
        raise PresentWorkError(f"{path}:{line_number}: missing required field 'frame'")
    parsed["frame"] = _parse_uint(fields["frame"], label=f"{path}:{line_number}:frame")
    return parsed


def _load_rows(path: Path, pattern: re.Pattern[str], *, row_name: str,
               fields: dict[str, str],
               optional_uint_fields: tuple[str, ...] = ()) -> dict[int, dict[str, int | Decimal]]:
    rows: dict[int, dict[str, int | Decimal]] = {}
    try:
        handle = path.open("r", encoding="utf-8", errors="replace")
    except OSError as exc:
        raise PresentWorkError(f"cannot read {row_name} log {path}: {exc}") from exc
    with handle:
        for line_number, line in enumerate(handle, start=1):
            for match in pattern.finditer(line):
                row = _parse_row(match.group(1), path=path, line_number=line_number,
                                 required_fields=fields,
                                 optional_uint_fields=optional_uint_fields)
                frame = int(row["frame"])
                if frame in rows:
                    raise PresentWorkError(
                        f"{path}:{line_number}: duplicate {row_name} row for frame {frame}"
                    )
                rows[frame] = row
    return rows


def _load_work_rows(paths: tuple[Path, ...]) -> dict[int, dict[str, int | Decimal]]:
    rows: dict[int, dict[str, int | Decimal]] = {}
    fields = {key: "uint" for key in WORK_FIELDS}
    for path in paths:
        for frame, row in _load_rows(
            path, WORK_ROW_RE, row_name="perf-work", fields=fields,
            optional_uint_fields=WORK_QUEUE_FIELDS,
        ).items():
            if frame in rows:
                raise PresentWorkError(f"duplicate perf-work row for frame {frame} across logs")
            rows[frame] = row
    return rows


def _queue_extension_present(
    row: dict[str, int | Decimal], fields: tuple[str, ...], *, frame: int, source: str,
) -> bool:
    present = [field for field in fields if field in row]
    if present and len(present) != len(fields):
        missing = [field for field in fields if field not in row]
        raise PresentWorkError(
            f"frame {frame}: partial {source} queue extension; missing {', '.join(missing)}"
        )
    return bool(present)


def _validate_queue_row(frame: int, m: dict[str, Any]) -> None:
    items = m["dq_ready"] + m["dq_direct"]
    expected_calls = items + m["dq_flush_requests"] + m["timeout_flushes"]
    if m["dq_calls"] != expected_calls:
        raise PresentWorkError(
            f"frame {frame}: dq_calls={m['dq_calls']} but call classes total {expected_calls}"
        )
    if m["chunks"] > items:
        raise PresentWorkError(f"frame {frame}: chunks exceed ready plus direct dequeues")
    if m["dq_direct"] > m["dq_ingests"]:
        raise PresentWorkError(f"frame {frame}: dq_direct exceeds dq_ingests")
    m["dq_other_ns"] = m["dequeue_ns"] - sum(m[key] for key in DEQUEUE_PHASES)
    if m["dq_other_ns"] < 0:
        raise PresentWorkError(f"frame {frame}: exclusive dequeue timing parts exceed dequeue_ns")

    m["dq_unattributed_cv_waits"] = (m["dq_idle_waits"] + m["dq_deferred_waits"]
                                    - m["dq_notifies"] - m["dq_cv_timeouts"])
    if m["dq_unattributed_cv_waits"] < 0 or m["dq_cv_timeouts"] > m["dq_deferred_waits"]:
        raise PresentWorkError(f"frame {frame}: notify and timeout counts exceed eligible waits")
    m["dq_unattributed_cv_ns"] = (m["dq_idle_ns"] + m["dq_deferred_ns"]
                                 - m["dq_to_notify_ns"] - m["dq_after_notify_ns"]
                                 - m["dq_cv_timeout_ns"])
    if m["dq_unattributed_cv_ns"] < 0:
        raise PresentWorkError(f"frame {frame}: disjoint CV timing subsets exceed empty wait time")
    if m["dq_cv_timeout_ns"] > m["dq_deferred_ns"]:
        raise PresentWorkError(f"frame {frame}: expired empty waits exceed deferred wait time")
    for count, duration in (
        ("dq_notifies", "dq_to_notify_ns"), ("dq_notifies", "dq_after_notify_ns"),
        ("dq_cv_timeouts", "dq_cv_timeout_ns"), ("dq_unattributed_cv_waits", "dq_unattributed_cv_ns"),
        ("dq_idle_waits", "dq_idle_ns"), ("dq_deferred_waits", "dq_deferred_ns"),
        ("dq_retry_waits", "dq_retry_ns"), ("dq_spins", "dq_spin_ns"),
        ("dq_ready", "dq_ready_ns"), ("dq_ingests", "dq_ingest_ns"),
        ("lookahead_ingests", "lookahead_ingest_ns"), ("wake_calls", "wake_ns"),
    ):
        if not m[count] and m[duration]:
            raise PresentWorkError(f"frame {frame}: {duration} with no {count}")

    calls, gaps = m["publish_calls"], m["publish_gaps"]
    first, rest, maximum = m["publish_first_ns"], m["publish_rest_ns"], m["publish_max_ns"]
    scenes = m["publish_scene_samples"]
    pre_scene = m["publish_tail_ns"] + m["publish_to_scene_ns"]
    if gaps > calls:
        raise PresentWorkError(f"frame {frame}: publish_gaps exceeds publish_calls")
    if m["wake_calls"] > calls:
        raise PresentWorkError(f"frame {frame}: wake_calls exceeds publish_calls")
    if scenes > 1 or (scenes and not gaps) or (not scenes and pre_scene) or pre_scene > first:
        raise PresentWorkError(f"frame {frame}: invalid first publication scene bracket")
    if not first <= maximum <= max(first, rest):
        raise PresentWorkError(f"frame {frame}: publish_max_ns must be within observed gaps")
    # A clock hole can remove the first gap. A zero duration alone cannot
    # distinguish a missing clock point from two identical QPC readings.
    first_observed = bool(first or scenes or (calls and calls == gaps))
    rest_count = gaps - int(first_observed)
    if rest_count < 0 or rest > maximum * rest_count:
        raise PresentWorkError(f"frame {frame}: inconsistent publication gap totals")
    covered = calls and gaps == calls and not m["publish_fallbacks"]
    m["publish_interval_ns"] = first + rest if covered else None
    m["publish_scene_to_first_ns"] = first - pre_scene if scenes else None
    if not first_observed:
        m["publish_first_ns"] = None
    if not gaps:
        m["publish_max_ns"] = None
    if not covered and not rest_count:
        m["publish_rest_ns"] = None
    if not scenes:
        m["publish_tail_ns"] = m["publish_to_scene_ns"] = None


def _join_rows(host: Path, producer: Path, first: int, last: int) -> list[dict[str, Any]]:
    host_rows = _load_rows(host, HOST_ROW_RE, row_name="perf-frame", fields=HOST_FIELDS)
    work_rows = _load_work_rows((host, producer))
    producer_rows = _load_rows(producer, PRODUCER_ROW_RE, row_name="producer-frame",
                               fields={key: "uint" for key in PRODUCER_FIELDS},
                               optional_uint_fields=PRODUCER_QUEUE_FIELDS)

    requested = range(first, last + 1)
    result: list[dict[str, Any]] = []
    missing: list[str] = []
    extension_modes: set[bool] = set()
    for frame in requested:
        host_row = host_rows.get(frame)
        work_row = work_rows.get(frame)
        producer_row = producer_rows.get(frame)
        absent = [name for name, row in (("perf-frame", host_row), ("perf-work", work_row),
                                         ("producer-frame", producer_row)) if row is None]
        if absent:
            missing.append(f"{frame}: {', '.join(absent)}")
            continue

        assert host_row is not None and work_row is not None and producer_row is not None
        work_extended = _queue_extension_present(
            work_row, WORK_QUEUE_FIELDS, frame=frame, source="WORK"
        )
        producer_extended = _queue_extension_present(
            producer_row, PRODUCER_QUEUE_FIELDS, frame=frame, source="PRODUCER"
        )
        if work_extended != producer_extended:
            raise PresentWorkError(
                f"frame {frame}: queue extension must be present in both WORK and PRODUCER rows"
            )
        extension_modes.add(work_extended)
        if producer_row["indexed_fallbacks"] > producer_row["const_fallbacks"]:
            raise PresentWorkError(f"frame {frame}: indexed fallbacks exceed all constant fallbacks")
        if host_row["present_encoded"] != 1:
            raise PresentWorkError(f"frame {frame}: present_encoded must equal 1")
        if host_row["gpu_command_buffer_errors"] != 0:
            raise PresentWorkError(
                f"frame {frame}: gpu_command_buffer_errors must be 0, "
                f"got {host_row['gpu_command_buffer_errors']}"
            )
        wall_ms = host_row["wall_ms"]
        assert isinstance(wall_ms, Decimal)
        if wall_ms <= 0:
            raise PresentWorkError(f"frame {frame}: wall_ms must be positive")
        wait_ms = host_row["present_acquire_wait_ms"]
        assert isinstance(wait_ms, Decimal)
        if wait_ms < 0:
            raise PresentWorkError(f"frame {frame}: present_acquire_wait_ms must be nonnegative")

        metrics: dict[str, Any] = {**host_row, **work_row, **producer_row}
        del metrics["frame"]
        if work_extended:
            _validate_queue_row(frame, metrics)
        result.append({"ordinal": frame, "metrics": metrics})
    if missing:
        excerpt = "; ".join(missing[:20])
        remainder = len(missing) - min(len(missing), 20)
        suffix = f"; and {remainder} more" if remainder else ""
        raise PresentWorkError(f"incomplete ordinal join in [{first}, {last}]: {excerpt}{suffix}")
    if len(extension_modes) > 1:
        raise PresentWorkError(
            f"mixed v1/v2 queue-extension rows in selected window [{first}, {last}]"
        )
    return result


def _json_number(value: int | float | Decimal | None) -> int | float | None:
    if isinstance(value, Decimal):
        return float(value)
    return value


def _wall_summary(rows: list[dict[str, Any]]) -> dict[str, int | float | None]:
    values = [row["metrics"]["wall_ms"] for row in rows]
    if not values:
        return {"sample_count": 0, "median": None, "p95": None, "p99": None,
                "max": None, "mean": None, "sum": None}
    ordered = sorted(values)

    def nearest_rank(percent: int) -> Decimal:
        rank = max(1, (percent * len(ordered) + 99) // 100)
        index = rank - 1
        return ordered[index]

    return {
        "sample_count": len(values),
        "median": _json_number(statistics.median(values)),
        "p95": _json_number(nearest_rank(95)),
        "p99": _json_number(nearest_rank(99)),
        "max": _json_number(max(values)),
        "mean": _json_number(sum(values) / len(values)),
        "sum": _json_number(sum(values)),
    }


def _metric_summary(
    rows: list[dict[str, Any]], metric_names: tuple[str, ...],
) -> dict[str, dict[str, int | float | None]]:
    summaries: dict[str, dict[str, int | float | None]] = {}
    for name in metric_names:
        values = [row["metrics"][name] for row in rows if row["metrics"][name] is not None]
        total = sum(values)
        empty = None if name in QUEUE_METRICS else 0
        summaries[name] = {
            "sample_count": len(values),
            "nonzero_count": sum(value != 0 for value in values),
            "mean": _json_number(total / len(values)) if values else empty,
            "total": _json_number(total) if values else empty,
            "max": _json_number(max(values)) if values else empty,
        }
    return summaries


def _raw_row(row: dict[str, Any]) -> dict[str, Any]:
    return {
        "ordinal": row["ordinal"],
        "metrics": {key: _json_number(value) for key, value in row["metrics"].items()},
    }


def _gap_coverage(rows: list[dict[str, Any]], *, queue_extension: bool) -> dict[str, Any] | None:
    if not queue_extension:
        return None
    valid_count = 0
    first_uncovered: list[dict[str, Any]] = []
    for row in rows:
        metrics = row["metrics"]
        reasons = []
        if metrics["publish_calls"] == 0:
            reasons.append("no_publish_calls")
        elif metrics["publish_gaps"] != metrics["publish_calls"]:
            reasons.append("missing_publish_gaps")
        if metrics["publish_fallbacks"] != 0:
            reasons.append("publish_fallbacks")
        if reasons:
            if len(first_uncovered) < 10:
                first_uncovered.append({"ordinal": row["ordinal"], "reasons": reasons})
        else:
            valid_count += 1
    return {
        "selected_frame_count": len(rows),
        "fully_covered_frame_count": valid_count,
        "uncovered_frame_count": len(rows) - valid_count,
        "coverage_fraction": valid_count / len(rows) if rows else None,
        "first_uncovered_samples": first_uncovered,
        "first_uncovered_samples_truncated": len(rows) - valid_count > len(first_uncovered),
        "missing_gap_intervals_inferred": False,
    }


def _cohort(
    rows: list[dict[str, Any]], metric_names: tuple[str, ...], *, queue_extension: bool,
) -> dict[str, Any]:
    worst = sorted(rows, key=lambda row: (-row["metrics"]["wall_ms"], row["ordinal"]))[:10]
    result = {
        "sample_count": len(rows),
        "wall_ms": _wall_summary(rows),
        "metrics": _metric_summary(rows, metric_names),
        "worst_frames_by_wall_ms": [_raw_row(row) for row in worst],
    }
    gap_coverage = _gap_coverage(rows, queue_extension=queue_extension)
    if gap_coverage is not None:
        result["valid_gap_chain_coverage"] = gap_coverage
    return result


def _grouped_wall(rows: list[dict[str, Any]]) -> dict[str, dict[str, Any]]:
    group_fields = (
        "command_buffers",
        "final_closes",
        "timeout_flushes",
        "const_fallbacks",
        "ring_slow",
    )
    result: dict[str, dict[str, Any]] = {}
    for field in group_fields:
        groups: dict[int, list[dict[str, Any]]] = defaultdict(list)
        for row in rows:
            groups[row["metrics"][field]].append(row)
        result[field] = {
            str(value): _wall_summary(group_rows)
            for value, group_rows in sorted(groups.items())
        }
    return result


def analyze(
    host: Path, producer: Path, first: int = 13861, last: int = 17880, *, include_rows: bool = False,
) -> dict[str, Any]:
    if first < 1 or last < first or last > UINT64_MAX:
        raise PresentWorkError(f"invalid ordinal window [{first}, {last}]")
    rows = _join_rows(host, producer, first, last)
    if not rows:
        raise PresentWorkError("ordinal window contains no frames")
    queue_extension = WORK_QUEUE_FIELDS[0] in rows[0]["metrics"]
    slow = [row for row in rows if row["metrics"]["wall_ms"] > FRAME_INTERVAL_MS]
    rest = [row for row in rows if row["metrics"]["wall_ms"] <= FRAME_INTERVAL_MS]
    slow_count = max(1, (len(rows) + 19) // 20)
    ranked = sorted(rows, key=lambda row: (-row["metrics"]["wall_ms"], row["ordinal"]))
    slowest, fastest = ranked[:slow_count], ranked[slow_count:]
    metric_names = METRIC_NAMES + (QUEUE_METRICS if queue_extension else ())
    scope = {
        "wall_ms": "Time between encoder Present snapshots, including the prior tail submit.",
        "producer": "Elapsed PE calls for the requesting ordinal, including bridge overhead.",
        "worker": "FIFO work through this Present, including its tail submit.",
        "overlap": "Producer and worker overlap. Ring and allocator calls may be nested in encode_ns.",
        "group_clear": "Each side resets its own counters after emitting a Present ordinal.",
    }
    validation: dict[str, Any] = {
        "ordinal_join": "exact",
        "missing_or_duplicate_rows": "rejected",
        "present_encoded_required": 1,
        "gpu_command_buffer_errors_required": 0,
        "positive_wall_intervals_required": True,
    }
    if queue_extension:
        validation["queue_extension"] = "complete paired WORK and PRODUCER fields on every selected ordinal"
        scope.update({
            "dequeue_decomposition": (
                "dequeue_ns is partitioned into dq_ready_ns, dq_ingest_ns, dq_spin_ns, "
                "dq_lock_ns, dq_idle_ns, dq_deferred_ns, dq_retry_ns, and derived dq_other_ns. "
                "lookahead_ingest_ns is outside dequeue_ns."
            ),
            "dequeue_cv_wait": (
                "Empty waits end on predicate return with the mutex reacquired. The last notify "
                "splits covered waits. Timeouts and unstamped returns stay separate. "
                "Post-notify time includes scheduling and mutex reacquisition."
            ),
            "publish_gap_scope": (
                "publish_interval_ns requires an uninterrupted chain. Scene durations require "
                "a valid first BeginScene bracket. Missing observations are null."
            ),
        })
    report = {
        "schema": "dxmt9.present_work_analysis.v2" if queue_extension else "dxmt9.present_work_analysis.v1",
        "sources": {"host": str(host), "producer": str(producer)},
        "ordinal_window": {"first": first, "last": last, "sample_count": len(rows)},
        "validation": validation,
        "scope": scope,
        "cohort_definitions": {
            "all": "Every joined ordinal in the requested inclusive window.",
            "over_1000_over_60_ms": "wall_ms > 1000/60 ms.",
            "remaining": "wall_ms <= 1000/60 ms.",
            "slowest_5_percent": (
                f"Top ceil(N*0.05) frames by wall_ms (count={slow_count}); "
                "ties are ordered by ordinal."
            ),
            "fastest_95_percent": (
                f"Complement of slowest_5_percent (count={len(fastest)})."
            ),
        },
        "cohorts": {
            "all": _cohort(rows, metric_names, queue_extension=queue_extension),
            "over_1000_over_60_ms": _cohort(slow, metric_names, queue_extension=queue_extension),
            "remaining": _cohort(rest, metric_names, queue_extension=queue_extension),
            "slowest_5_percent": _cohort(slowest, metric_names, queue_extension=queue_extension),
            "fastest_95_percent": _cohort(fastest, metric_names, queue_extension=queue_extension),
        },
        "grouped_wall_ms": _grouped_wall(rows),
    }
    if include_rows:
        report["rows"] = [_raw_row(row) for row in rows]
    return report


def make_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=Path, required=True, help="dxmt9.log with present/work rows")
    parser.add_argument("--producer", type=Path, required=True,
                        help="*_dxmt9.log containing producer_frame rows")
    parser.add_argument("--first", type=int, default=13861, help="first inclusive ordinal (default: 13861)")
    parser.add_argument("--last", type=int, default=17880, help="last inclusive ordinal (default: 17880)")
    parser.add_argument("--include-rows", action="store_true",
                        help="include each validated Present and its metrics in ordinal order")
    parser.add_argument("--out", type=Path, required=True, help="write JSON report to this path")
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = make_parser()
    args = parser.parse_args(argv)
    try:
        if args.out.resolve() in (args.host.resolve(), args.producer.resolve()):
            raise PresentWorkError("report path would overwrite an input log")
        report = analyze(args.host, args.producer, args.first, args.last, include_rows=args.include_rows)
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    except (OSError, PresentWorkError) as exc:
        print(f"present work analysis failed: {exc}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
