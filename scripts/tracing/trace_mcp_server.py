#!/usr/bin/env python3
"""Built-in local stdio JSON-RPC 2.0 MCP server for dxmt9 tracing analysis & control.

Exposes:
  - Live control over dxmt9.trace.control.v1 AF_UNIX sockets.
  - Supervised run_experiment.py dry-run and bounded triggered execution.
  - Read-only offline analysis over sealed observations.sqlite, pinned Trace
    Processor .pftrace files, exported xctrace TOC/summary tables, and .flight dumps.
"""
from __future__ import annotations

import hashlib
import json
import re
import sqlite3
import subprocess
import sys
import time
import urllib.parse
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Any, Callable

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from scripts.tracing import tracing_consumer  # noqa: E402
from scripts.tracing.control_client import (  # noqa: E402
    ControlClient,
    ControlError,
    discover_sessions,
)

MCP_PROTOCOL_VERSION = "2025-03-26"
SERVER_NAME = "dxmt9-trace-mcp"
SERVER_VERSION = "0.1.0"
MAX_SQL_ROWS = 2000
MAX_SQL_TIMEOUT_SEC = 5.0
MAX_FLIGHT_LINES = 2048
_RUN_ID_RE = re.compile(r"^[A-Za-z0-9._-]+$")
_READ_SQL_PREFIX_RE = re.compile(r"^\s*(?:SELECT|WITH|EXPLAIN)\b", re.IGNORECASE)


def _sha256_file(path: Path) -> str | None:
    if not path.is_file():
        return None
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _envelope(
    data: Any,
    *,
    status: str = "ok",
    qualification: str = "unknown",
    loss: Any = None,
    clock_domain: str = "unspecified",
    pretrigger_recorder_active: bool | None = None,
    artifact_digests: dict[str, str | None] | None = None,
) -> dict[str, Any]:
    return {
        "status": status,
        "qualification": qualification,
        "loss": loss if loss is not None else {},
        "clock_domain": clock_domain,
        "pretrigger_recorder_active": pretrigger_recorder_active,
        "artifact_digests": artifact_digests or {},
        "data": data,
    }


def _contain_path(raw_path: str | Path, allowed_roots: tuple[Path, ...]) -> Path:
    candidate = Path(raw_path)
    if not candidate.is_absolute():
        raise ValueError("path must be absolute")
    resolved = candidate.resolve(strict=True)
    for root in allowed_roots:
        resolved_root = root.resolve()
        try:
            resolved.relative_to(resolved_root)
            return resolved
        except ValueError:
            continue
    raise ValueError(f"path outside allowed roots: {candidate}")


def _validate_read_only_sql(sql: str) -> str:
    stripped = sql.strip()
    if not stripped:
        raise ValueError("SQL query must be non-empty")
    if ";" in stripped.rstrip(";"):
        raise ValueError("multiple SQL statements are not allowed")
    cleaned = stripped.rstrip(";")
    if not _READ_SQL_PREFIX_RE.match(cleaned):
        raise ValueError("only read-only SELECT/WITH/EXPLAIN queries are allowed")
    return cleaned


def _parse_toc_schemas(toc_xml_path: Path) -> list[dict[str, Any]]:
    tree = ET.parse(toc_xml_path)
    root = tree.getroot()
    runs: list[dict[str, Any]] = []
    for run in root.findall(".//run"):
        run_info: dict[str, Any] = {"number": run.attrib.get("number"), "schemas": []}
        for table in run.findall(".//data/table"):
            schema = table.attrib.get("schema")
            if schema:
                run_info["schemas"].append(schema)
        runs.append(run_info)
    return runs


TOOL_DEFINITIONS: list[dict[str, Any]] = [
    {
        "name": "trace_list_sessions",
        "description": "Discover active dxmt9 AF_UNIX control sockets and hello metadata.",
        "inputSchema": {"type": "object", "properties": {}, "additionalProperties": False},
    },
    {
        "name": "trace_status",
        "description": "Read live trigger, capture, and external sidecar state from a control socket.",
        "inputSchema": {
            "type": "object",
            "properties": {"socket_path": {"type": "string"}},
            "required": ["socket_path"],
            "additionalProperties": False,
        },
    },
    {
        "name": "trace_arm_triggers",
        "description": "Install trigger rules on an active dxmt9 control session.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "socket_path": {"type": "string"},
                "rules_text": {"type": "string"},
                "rules": {"type": "array", "items": {"type": "object"}},
            },
            "required": ["socket_path"],
            "additionalProperties": False,
        },
    },
    {
        "name": "trace_disarm_triggers",
        "description": "Disarm all trigger rules on an active dxmt9 control session.",
        "inputSchema": {
            "type": "object",
            "properties": {"socket_path": {"type": "string"}},
            "required": ["socket_path"],
            "additionalProperties": False,
        },
    },
    {
        "name": "trace_fire_now",
        "description": "Trigger an immediate manual capture or dump on a live session.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "socket_path": {"type": "string"},
                "duration_ms": {"type": "integer", "minimum": 100, "maximum": 1800000},
                "post_trigger_ms": {"type": "integer", "minimum": 0, "maximum": 600000},
                "actions": {"type": "array", "items": {"type": "string"}},
                "reason": {"type": "string"},
            },
            "required": ["socket_path"],
            "additionalProperties": False,
        },
    },
    {
        "name": "trace_stop_capture",
        "description": "Request bounded graceful finalization of an active Perfetto session.",
        "inputSchema": {
            "type": "object",
            "properties": {"socket_path": {"type": "string"}},
            "required": ["socket_path"],
            "additionalProperties": False,
        },
    },
    {
        "name": "trace_plan_run",
        "description": "Run run_experiment.py --trace-dry-run with trigger and sidecar flags without launching Wine.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "app": {"type": "string"},
                "trace_profile": {"type": "string"},
                "trace_trigger": {"type": "array", "items": {"type": "string"}},
                "trace_sidecar": {"type": "string", "enum": ["off", "attach-on-trigger", "window-pretrigger"]},
                "trace_sidecar_template": {"type": "string"},
                "trace_sidecar_window": {"type": "integer", "minimum": 1},
                "trace_sidecar_post_ms": {"type": "integer", "minimum": 0},
                "timeout_sec": {"type": "number", "exclusiveMinimum": 0},
            },
            "required": ["app"],
            "additionalProperties": False,
        },
    },
    {
        "name": "trace_run_triggered",
        "description": "Launch a bounded triggered experiment via run_experiment.py with a mandatory positive timeout.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "app": {"type": "string"},
                "trace_profile": {"type": "string"},
                "trace_trigger": {"type": "array", "items": {"type": "string"}},
                "trace_sidecar": {"type": "string", "enum": ["off", "attach-on-trigger", "window-pretrigger"]},
                "trace_sidecar_template": {"type": "string"},
                "trace_sidecar_window": {"type": "integer", "minimum": 1},
                "trace_sidecar_post_ms": {"type": "integer", "minimum": 0},
                "trace_require_fire": {"type": "boolean"},
                "timeout_sec": {"type": "number", "exclusiveMinimum": 0, "maximum": 600},
            },
            "required": ["app", "timeout_sec"],
            "additionalProperties": False,
        },
    },
    {
        "name": "trace_list_artifacts",
        "description": "List sealed trace attempts and artifacts under allowed output roots.",
        "inputSchema": {
            "type": "object",
            "properties": {"limit": {"type": "integer", "minimum": 1, "maximum": 200}},
            "additionalProperties": False,
        },
    },
    {
        "name": "trace_query_observations",
        "description": "Run a read-only SQL query against a sealed observations.sqlite store.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "db_path": {"type": "string"},
                "sql": {"type": "string"},
                "limit": {"type": "integer", "minimum": 1, "maximum": MAX_SQL_ROWS},
            },
            "required": ["db_path", "sql"],
            "additionalProperties": False,
        },
    },
    {
        "name": "trace_query_pftrace",
        "description": "Run a read-only SQL query against a .pftrace via the pinned Trace Processor.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "pftrace_path": {"type": "string"},
                "sql": {"type": "string"},
                "limit": {"type": "integer", "minimum": 1, "maximum": MAX_SQL_ROWS},
            },
            "required": ["pftrace_path", "sql"],
            "additionalProperties": False,
        },
    },
    {
        "name": "trace_inspect_xctrace",
        "description": "Inspect exported TOC XML and sidecar receipt for a sealed .trace artifact.",
        "inputSchema": {
            "type": "object",
            "properties": {"trace_path": {"type": "string"}},
            "required": ["trace_path"],
            "additionalProperties": False,
        },
    },
    {
        "name": "trace_read_flight",
        "description": "Read bounded chronological records from a dxmt9 .flight crash/trigger dump.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "flight_path": {"type": "string"},
                "max_lines": {"type": "integer", "minimum": 1, "maximum": MAX_FLIGHT_LINES},
            },
            "required": ["flight_path"],
            "additionalProperties": False,
        },
    },
]


class Dxmt9TraceMcpServer:
    """Testable stdio MCP server implementation over sockets and sealed stores."""

    def __init__(
        self,
        repo_root: Path = REPO_ROOT,
        *,
        allowed_roots: tuple[Path, ...] | None = None,
        runtime_dir: Path | None = None,
        flight_log_dir: Path | None = None,
        processor_resolver: Callable[[], tuple[Path, dict[str, Any]]] | None = None,
        processor_runner: Callable[[Path, Path, str], str] | None = None,
        runner_exec: Callable[[list[str], float], subprocess.CompletedProcess[str]] | None = None,
    ) -> None:
        self.repo_root = repo_root.resolve()
        if allowed_roots is None:
            default_flight = flight_log_dir or (Path.home() / "Library" / "Logs" / "dxmt9")
            self.allowed_roots = (
                self.repo_root / "experiments" / "output",
                self.repo_root / "traces",
                default_flight,
            )
        else:
            self.allowed_roots = tuple(r.resolve() for r in allowed_roots)
        self.runtime_dir = runtime_dir
        self._processor_resolver = processor_resolver or tracing_consumer.resolve_pinned_processor
        self._processor_runner = processor_runner or tracing_consumer._run_query
        self._runner_exec = runner_exec or self._default_runner_exec

    @staticmethod
    def _default_runner_exec(cmd: list[str], timeout_sec: float) -> subprocess.CompletedProcess[str]:
        return subprocess.run(cmd, cwd=REPO_ROOT, text=True, capture_output=True, timeout=timeout_sec)

    def _find_attempt_dir(self, run_id: str) -> Path | None:
        if not _RUN_ID_RE.match(run_id):
            raise ValueError("invalid run_id")
        for root in self.allowed_roots:
            if not root.is_dir():
                continue
            for manifest in root.rglob("trace-manifest.json"):
                if manifest.parent.name == run_id:
                    return _contain_path(manifest.parent, self.allowed_roots)
        return None

    def _build_experiment_cmd(self, args: dict[str, Any], *, dry_run: bool) -> list[str]:
        cmd = [
            "bash",
            str(self.repo_root / "scripts" / "run_python.sh"),
            str(self.repo_root / "scripts" / "run_apps" / "run_experiment.py"),
            "run",
            str(args["app"]),
            "--trace-profile",
            str(args.get("trace_profile", "overview")),
        ]
        if dry_run:
            cmd.append("--trace-dry-run")
        for trig in args.get("trace_trigger") or []:
            cmd.extend(["--trace-trigger", str(trig)])
        if args.get("trace_sidecar"):
            cmd.extend(["--trace-sidecar", str(args["trace_sidecar"])])
        if args.get("trace_sidecar_template"):
            cmd.extend(["--trace-sidecar-template", str(args["trace_sidecar_template"])])
        if args.get("trace_sidecar_window") is not None:
            cmd.extend(["--trace-sidecar-window", str(int(args["trace_sidecar_window"]))])
        if args.get("trace_sidecar_post_ms") is not None:
            cmd.extend(["--trace-sidecar-post-ms", str(int(args["trace_sidecar_post_ms"]))])
        if args.get("trace_require_fire"):
            cmd.append("--trace-require-fire")
        if args.get("timeout_sec") is not None:
            cmd.extend(["--timeout", str(float(args["timeout_sec"]))])
        return cmd

    def _attempt_receipt_metadata(self, artifact_dir: Path) -> tuple[str, dict[str, Any], bool | None, dict[str, str | None]]:
        qualification = "unknown"
        loss: dict[str, Any] = {}
        pretrigger_active: bool | None = None
        digests: dict[str, str | None] = {}
        manifest_path = artifact_dir / "trace-manifest.json"
        if manifest_path.is_file():
            digests["trace-manifest.json"] = _sha256_file(manifest_path)
            try:
                manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
                q = manifest.get("qualification", {})
                if isinstance(q, dict):
                    qualification = "qualified" if q.get("required_trace_qualified") else str(q.get("status", "unqualified"))
                sidecar = manifest.get("sidecar")
                if isinstance(sidecar, dict):
                    pretrigger_active = sidecar.get("pretrigger_recorder_active")
            except (OSError, json.JSONDecodeError):
                qualification = "unreadable_manifest"
        receipt_path = artifact_dir / "trace-receipt.json"
        if receipt_path.is_file():
            digests["trace-receipt.json"] = _sha256_file(receipt_path)
            try:
                receipt = json.loads(receipt_path.read_text(encoding="utf-8"))
                if isinstance(receipt.get("loss"), dict):
                    loss = receipt["loss"]
                if qualification == "unknown":
                    qualification = str(receipt.get("status", "unknown"))
            except (OSError, json.JSONDecodeError):
                pass
        return qualification, loss, pretrigger_active, digests

    def call_tool(self, name: str, args: dict[str, Any]) -> dict[str, Any]:
        if name == "trace_list_sessions":
            sessions = discover_sessions(self.runtime_dir)
            return _envelope(sessions, qualification="live", clock_domain="host-monotonic")

        if name == "trace_status":
            with ControlClient(args["socket_path"]) as client:
                st = client.status()
            return _envelope(st, qualification="live", clock_domain="host-monotonic")

        if name == "trace_arm_triggers":
            with ControlClient(args["socket_path"]) as client:
                res = client.arm_triggers(
                    rules=args.get("rules"),
                    rules_text=args.get("rules_text"),
                )
            return _envelope(res, qualification="live", clock_domain="host-monotonic")

        if name == "trace_disarm_triggers":
            with ControlClient(args["socket_path"]) as client:
                res = client.disarm_triggers()
            return _envelope(res, qualification="live", clock_domain="host-monotonic")

        if name == "trace_fire_now":
            with ControlClient(args["socket_path"]) as client:
                res = client.fire_now(
                    duration_ms=int(args.get("duration_ms", 5000)),
                    post_trigger_ms=int(args.get("post_trigger_ms", 1000)),
                    actions=args.get("actions"),
                    reason=str(args.get("reason", "mcp_manual")),
                )
            return _envelope(res, qualification="live", clock_domain="host-monotonic")

        if name == "trace_stop_capture":
            with ControlClient(args["socket_path"]) as client:
                res = client.stop_capture()
            return _envelope(res, qualification="live", clock_domain="host-monotonic")

        if name == "trace_plan_run":
            cmd = self._build_experiment_cmd(args, dry_run=True)
            res = self._runner_exec(cmd, 60.0)
            payload = json.loads(res.stdout) if res.stdout.strip().startswith("{") else {"raw": res.stdout, "stderr": res.stderr}
            return _envelope(
                payload,
                status="ok" if res.returncode == 0 else "error",
                qualification="dry-run",
                pretrigger_recorder_active=(args.get("trace_sidecar") == "window-pretrigger"),
            )

        if name == "trace_run_triggered":
            timeout_sec = float(args["timeout_sec"])
            if timeout_sec <= 0:
                raise ValueError("timeout_sec must be positive")
            cmd = self._build_experiment_cmd(args, dry_run=False)
            res = self._runner_exec(cmd, timeout_sec + 60.0)
            return _envelope(
                {"returncode": res.returncode, "stdout": res.stdout[-4000:], "stderr": res.stderr[-4000:]},
                status="ok" if res.returncode == 0 else "error",
                qualification="qualified" if res.returncode == 0 else "failed",
                pretrigger_recorder_active=(args.get("trace_sidecar") == "window-pretrigger"),
            )

        if name == "trace_list_artifacts":
            limit = min(200, max(1, int(args.get("limit", 50))))
            items: list[dict[str, Any]] = []
            for root in self.allowed_roots:
                if not root.is_dir():
                    continue
                for manifest in sorted(root.rglob("trace-manifest.json"), reverse=True):
                    if len(items) >= limit:
                        break
                    resolved = _contain_path(manifest, self.allowed_roots)
                    qual, loss, pretrig, _ = self._attempt_receipt_metadata(resolved.parent)
                    items.append({
                        "run_id": resolved.parent.name,
                        "dir": str(resolved.parent),
                        "manifest": str(resolved),
                        "observations_sqlite": str(resolved.parent / "observations.sqlite")
                        if (resolved.parent / "observations.sqlite").is_file() else None,
                        "pftrace": str(resolved.parent / "engine.pftrace")
                        if (resolved.parent / "engine.pftrace").is_file() else None,
                        "qualification": qual,
                        "loss": loss,
                        "pretrigger_recorder_active": pretrig,
                    })
            return _envelope(items, qualification="index")

        if name == "trace_query_observations":
            db_path = _contain_path(args["db_path"], self.allowed_roots)
            sql = _validate_read_only_sql(str(args["sql"]))
            limit = min(MAX_SQL_ROWS, max(1, int(args.get("limit", 200))))
            qual, loss, pretrig, digests = self._attempt_receipt_metadata(db_path.parent)
            digests[db_path.name] = _sha256_file(db_path)
            uri = f"file:{urllib.parse.quote(str(db_path))}?mode=ro"
            conn = sqlite3.connect(uri, uri=True, timeout=MAX_SQL_TIMEOUT_SEC)
            try:
                conn.execute("PRAGMA query_only = ON")
                deadline = time.monotonic() + MAX_SQL_TIMEOUT_SEC
                conn.set_progress_handler(lambda: 1 if time.monotonic() > deadline else 0, 1000)
                cur = conn.execute(sql)
                cols = [d[0] for d in (cur.description or [])]
                rows = cur.fetchmany(limit + 1)
                truncated = len(rows) > limit
                rows = rows[:limit]
            finally:
                conn.close()
            return _envelope(
                {"columns": cols, "rows": [list(r) for r in rows], "truncated": truncated},
                qualification=qual,
                loss=loss,
                clock_domain="per-row-explicit",
                pretrigger_recorder_active=pretrig,
                artifact_digests=digests,
            )

        if name == "trace_query_pftrace":
            pftrace_path = _contain_path(args["pftrace_path"], self.allowed_roots)
            sql = _validate_read_only_sql(str(args["sql"]))
            limit = min(MAX_SQL_ROWS, max(1, int(args.get("limit", 200))))
            qual, loss, pretrig, digests = self._attempt_receipt_metadata(pftrace_path.parent)
            digests[pftrace_path.name] = _sha256_file(pftrace_path)
            binary, lock = self._processor_resolver()
            csv_out = self._processor_runner(binary, pftrace_path, f"SELECT * FROM ({sql}) LIMIT {limit + 1}")
            rows = tracing_consumer._csv_rows(csv_out)
            truncated = len(rows) > limit
            rows = rows[:limit]
            return _envelope(
                {"processor_version": lock.get("version"), "rows": rows, "truncated": truncated},
                qualification=qual,
                loss=loss,
                clock_domain="perfetto-trace-clock",
                pretrigger_recorder_active=pretrig,
                artifact_digests=digests,
            )

        if name == "trace_inspect_xctrace":
            trace_path = _contain_path(args["trace_path"], self.allowed_roots)
            toc_path = Path(str(trace_path) + ".toc.xml")
            sidecar_receipt_path = trace_path.parent / "sidecar-receipt.json"
            if not sidecar_receipt_path.is_file():
                alt = Path(str(trace_path) + ".sidecar-receipt.json")
                if alt.is_file():
                    sidecar_receipt_path = alt
            digests: dict[str, str | None] = {}
            sidecar_receipt: dict[str, Any] | None = None
            pretrig: bool | None = None
            qual = "unknown"
            if sidecar_receipt_path.is_file():
                digests[sidecar_receipt_path.name] = _sha256_file(sidecar_receipt_path)
                sidecar_receipt = json.loads(sidecar_receipt_path.read_text(encoding="utf-8"))
                qual = str(sidecar_receipt.get("status", "unknown"))
                pretrig = sidecar_receipt.get("pretrigger_recorder_active")
            runs: list[dict[str, Any]] = []
            if toc_path.is_file():
                digests[toc_path.name] = _sha256_file(toc_path)
                runs = _parse_toc_schemas(toc_path)
            return _envelope(
                {"trace_path": str(trace_path), "runs": runs, "sidecar_receipt": sidecar_receipt},
                qualification=qual,
                clock_domain="xctrace-relative",
                pretrigger_recorder_active=pretrig,
                artifact_digests=digests,
            )

        if name == "trace_read_flight":
            flight_path = _contain_path(args["flight_path"], self.allowed_roots)
            max_lines = min(MAX_FLIGHT_LINES, max(1, int(args.get("max_lines", 256))))
            lines = flight_path.read_text(encoding="utf-8", errors="replace").splitlines()
            truncated = len(lines) > max_lines
            return _envelope(
                {"lines": lines[-max_lines:], "total_lines": len(lines), "truncated": truncated},
                qualification="diagnostic-ring",
                clock_domain="clock_uptime_raw_ns",
                artifact_digests={flight_path.name: _sha256_file(flight_path)},
            )

        raise ValueError(f"unknown tool: {name}")

    def read_resource(self, uri: str) -> str:
        if uri == "dxmt9://sessions":
            return json.dumps(_envelope(discover_sessions(self.runtime_dir), qualification="live"), indent=2)
        if uri.startswith("dxmt9://attempts/"):
            rest = uri[len("dxmt9://attempts/") :]
            run_id, sep, leaf = rest.partition("/")
            if not sep or leaf not in ("manifest", "receipt"):
                raise ValueError(f"unsupported resource URI: {uri}")
            attempt_dir = self._find_attempt_dir(run_id)
            if attempt_dir is None:
                raise FileNotFoundError(f"attempt not found: {run_id}")
            if leaf == "manifest":
                path = attempt_dir / "trace-manifest.json"
                return path.read_text(encoding="utf-8")
            receipts: dict[str, Any] = {}
            for key, fname in (("perfetto", "trace-receipt.json"), ("sidecar", "sidecar-receipt.json")):
                fpath = attempt_dir / fname
                if fpath.is_file():
                    receipts[key] = json.loads(fpath.read_text(encoding="utf-8"))
            return json.dumps(receipts, indent=2, sort_keys=True)
        raise ValueError(f"unknown resource URI: {uri}")

    def handle_message(self, msg: dict[str, Any]) -> dict[str, Any] | None:
        method = msg.get("method")
        msg_id = msg.get("id")
        params = msg.get("params") or {}
        if method == "notifications/initialized" or msg_id is None:
            return None
        try:
            if method == "initialize":
                result: Any = {
                    "protocolVersion": MCP_PROTOCOL_VERSION,
                    "capabilities": {"tools": {}, "resources": {}},
                    "serverInfo": {"name": SERVER_NAME, "version": SERVER_VERSION},
                }
            elif method == "ping":
                result = {}
            elif method == "tools/list":
                result = {"tools": TOOL_DEFINITIONS}
            elif method == "tools/call":
                tool_name = str(params.get("name", ""))
                tool_args = params.get("arguments") or {}
                if not isinstance(tool_args, dict):
                    raise ValueError("tool arguments must be an object")
                payload = self.call_tool(tool_name, tool_args)
                result = {
                    "content": [{"type": "text", "text": json.dumps(payload, indent=2, sort_keys=True)}],
                    "isError": payload.get("status") == "error",
                }
            elif method == "resources/list":
                result = {
                    "resources": [
                        {"uri": "dxmt9://sessions", "name": "Active dxmt9 control sessions", "mimeType": "application/json"}
                    ]
                }
            elif method == "resources/templates/list":
                result = {
                    "resourceTemplates": [
                        {"uriTemplate": "dxmt9://attempts/{run_id}/manifest", "name": "Attempt manifest", "mimeType": "application/json"},
                        {"uriTemplate": "dxmt9://attempts/{run_id}/receipt", "name": "Attempt receipts", "mimeType": "application/json"},
                    ]
                }
            elif method == "resources/read":
                uri = str(params.get("uri", ""))
                text = self.read_resource(uri)
                result = {"contents": [{"uri": uri, "mimeType": "application/json", "text": text}]}
            else:
                return {"jsonrpc": "2.0", "id": msg_id, "error": {"code": -32601, "message": f"Method not found: {method}"}}
            return {"jsonrpc": "2.0", "id": msg_id, "result": result}
        except (ValueError, KeyError, FileNotFoundError, ControlError, OSError, sqlite3.Error,
                tracing_consumer.ConsumerError, ET.ParseError, subprocess.SubprocessError) as exc:
            return {"jsonrpc": "2.0", "id": msg_id, "error": {"code": -32000, "message": str(exc)}}


def _read_stdio_message(stream: Any) -> tuple[dict[str, Any] | None, bool]:
    """Read either NDJSON or Content-Length framed JSON-RPC message from stdin."""
    first = stream.readline()
    if not first:
        return None, False
    if first.lower().startswith(b"content-length:"):
        length = int(first.split(b":", 1)[1].strip())
        while True:
            hdr = stream.readline()
            if not hdr or hdr in (b"\r\n", b"\n"):
                break
        body = stream.read(length)
        if not body:
            return None, True
        return json.loads(body.decode("utf-8")), True
    stripped = first.strip()
    while not stripped:
        nxt = stream.readline()
        if not nxt:
            return None, False
        stripped = nxt.strip()
    return json.loads(stripped.decode("utf-8")), False


def _write_stdio_message(stream: Any, payload: dict[str, Any], use_content_length: bool) -> None:
    raw = json.dumps(payload, separators=(",", ":")).encode("utf-8")
    if use_content_length:
        stream.write(f"Content-Length: {len(raw)}\r\n\r\n".encode("ascii") + raw)
    else:
        stream.write(raw + b"\n")
    stream.flush()


def serve_stdio(server: Dxmt9TraceMcpServer | None = None) -> int:
    srv = server or Dxmt9TraceMcpServer()
    stdin = sys.stdin.buffer
    stdout = sys.stdout.buffer
    while True:
        try:
            msg, framed = _read_stdio_message(stdin)
        except Exception as exc:  # noqa: BLE001
            _write_stdio_message(
                stdout,
                {"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": f"parse error: {exc}"}},
                False,
            )
            continue
        if msg is None:
            return 0
        if not isinstance(msg, dict):
            _write_stdio_message(
                stdout,
                {"jsonrpc": "2.0", "id": None, "error": {"code": -32600, "message": "invalid request"}},
                framed,
            )
            continue
        reply = srv.handle_message(msg)
        if reply is not None:
            _write_stdio_message(stdout, reply, framed)


if __name__ == "__main__":
    raise SystemExit(serve_stdio())
