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
import math
import os
import re
import sqlite3
import stat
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
    default_runtime_dir,
    discover_sessions,
)

MCP_PROTOCOL_VERSION = "2025-03-26"
SERVER_NAME = "dxmt9-trace-mcp"
SERVER_VERSION = "0.1.0"
MAX_SQL_ROWS = 2000
MAX_SQL_TIMEOUT_SEC = 5.0
MAX_FLIGHT_LINES = 2048
MAX_FLIGHT_BYTES = 16 * 1024 * 1024
MAX_MCP_MESSAGE_BYTES = 4 * 1024 * 1024
MAX_MCP_HEADER_LINES = 32
MAX_MCP_HEADER_LINE_BYTES = 8192
_RUN_ID_RE = re.compile(r"^[A-Za-z0-9._-]+$")
_READ_SQL_PREFIX_RE = re.compile(r"^\s*(?:SELECT|WITH|EXPLAIN)\b", re.IGNORECASE)
_READ_SQL_WRAP_PREFIX_RE = re.compile(r"^\s*(?:SELECT|WITH)\b", re.IGNORECASE)
_FORBIDDEN_SQL_KEYWORD_RE = re.compile(
    r"\b(?:ATTACH|DETACH|CREATE|DROP|ALTER|INSERT|UPDATE|DELETE|REPLACE|PRAGMA|"
    r"VACUUM|REINDEX|INCLUDE|IMPORT|RUN_METRIC|LOAD_EXTENSION)\b",
    re.IGNORECASE,
)
_ALLOWED_SIDECAR_MODES = ("off", "attach-on-trigger", "window-pretrigger")
_ALLOWED_SQLITE_AUTH_ACTIONS = frozenset({
    sqlite3.SQLITE_SELECT,
    sqlite3.SQLITE_READ,
    sqlite3.SQLITE_FUNCTION,
})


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


def _validate_read_only_sql(sql: str, *, allow_explain: bool = True) -> str:
    if "\x00" in sql:
        raise ValueError("SQL query must not contain NUL bytes")
    stripped = sql.strip()
    if not stripped:
        raise ValueError("SQL query must be non-empty")
    cleaned = stripped[:-1].rstrip() if stripped.endswith(";") else stripped
    # Scan outside single-quoted literals and double-quoted/backtick/bracket
    # identifiers so embedded quotes cannot hide statements, comments, or DDL.
    unquoted_parts: list[str] = []
    i = 0
    n = len(cleaned)
    paren_depth = 0
    while i < n:
        ch = cleaned[i]
        if ch == "'":
            i += 1
            closed = False
            while i < n:
                if cleaned[i] == "'":
                    if i + 1 < n and cleaned[i + 1] == "'":
                        i += 2
                        continue
                    i += 1
                    closed = True
                    break
                i += 1
            if not closed:
                raise ValueError("unterminated string literal in SQL query")
            unquoted_parts.append(" ")
            continue
        if ch in ('"', "`"):
            quote = ch
            i += 1
            closed = False
            while i < n:
                if cleaned[i] == quote:
                    if i + 1 < n and cleaned[i + 1] == quote:
                        i += 2
                        continue
                    i += 1
                    closed = True
                    break
                i += 1
            if not closed:
                raise ValueError("unterminated quoted identifier in SQL query")
            unquoted_parts.append(" _id_ ")
            continue
        if ch == "[":
            close_idx = cleaned.find("]", i + 1)
            if close_idx == -1:
                raise ValueError("unterminated bracketed identifier in SQL query")
            i = close_idx + 1
            unquoted_parts.append(" _id_ ")
            continue
        if ch == "-" and i + 1 < n and cleaned[i + 1] == "-":
            raise ValueError("SQL line comments are not allowed")
        if ch == "/" and i + 1 < n and cleaned[i + 1] == "*":
            raise ValueError("SQL block comments are not allowed")
        if ch == "*" and i + 1 < n and cleaned[i + 1] == "/":
            raise ValueError("SQL block comments are not allowed")
        if ch == ";":
            raise ValueError("multiple SQL statements are not allowed")
        if ch == "(":
            paren_depth += 1
        elif ch == ")":
            paren_depth -= 1
            if paren_depth < 0:
                raise ValueError("unbalanced parentheses in SQL query")
        unquoted_parts.append(ch)
        i += 1
    if paren_depth != 0:
        raise ValueError("unbalanced parentheses in SQL query")
    unquoted = "".join(unquoted_parts)
    prefix_re = _READ_SQL_PREFIX_RE if allow_explain else _READ_SQL_WRAP_PREFIX_RE
    if not prefix_re.match(unquoted):
        allowed_desc = "SELECT/WITH/EXPLAIN" if allow_explain else "SELECT/WITH"
        raise ValueError(f"only read-only {allowed_desc} queries are allowed")
    match = _FORBIDDEN_SQL_KEYWORD_RE.search(unquoted)
    if match is not None:
        raise ValueError(f"disallowed SQL keyword: {match.group(0).upper()}")
    return cleaned


def _check_cli_token(value: Any, field: str) -> str:
    if not isinstance(value, str) or not value:
        raise ValueError(f"{field} must be a non-empty string")
    if "\x00" in value:
        raise ValueError(f"{field} must not contain NUL bytes")
    if value.startswith("-"):
        raise ValueError(f"{field} must not start with '-'")
    return value


def _validate_schema_value(value: Any, schema: dict[str, Any], path: str) -> None:
    expected = schema.get("type")
    if expected == "string":
        if not isinstance(value, str):
            raise ValueError(f"{path} must be a string")
    elif expected == "boolean":
        if not isinstance(value, bool):
            raise ValueError(f"{path} must be a boolean")
    elif expected == "integer":
        if not isinstance(value, int) or isinstance(value, bool):
            raise ValueError(f"{path} must be an integer")
    elif expected == "number":
        if not isinstance(value, (int, float)) or isinstance(value, bool) or not math.isfinite(value):
            raise ValueError(f"{path} must be a finite number")
    elif expected == "array":
        if not isinstance(value, list):
            raise ValueError(f"{path} must be an array")
        item_schema = schema.get("items")
        if isinstance(item_schema, dict):
            for idx, item in enumerate(value):
                _validate_schema_value(item, item_schema, f"{path}[{idx}]")
    elif expected == "object":
        if not isinstance(value, dict):
            raise ValueError(f"{path} must be an object")
        props = schema.get("properties")
        if isinstance(props, dict):
            for req in schema.get("required") or ():
                if req not in value:
                    raise ValueError(f"missing required argument: {path}.{req}" if path != "arguments" else f"missing required argument: {req}")
            if schema.get("additionalProperties") is False:
                extra = sorted(set(value.keys()) - set(props.keys()))
                if extra:
                    raise ValueError(f"unexpected argument(s): {', '.join(extra)}")
            for key, subval in value.items():
                if key in props:
                    _validate_schema_value(subval, props[key], key if path == "arguments" else f"{path}.{key}")
    if "enum" in schema and value not in schema["enum"]:
        raise ValueError(f"{path} must be one of {schema['enum']}")
    if isinstance(value, (int, float)) and not isinstance(value, bool):
        if "minimum" in schema and value < schema["minimum"]:
            raise ValueError(f"{path} must be >= {schema['minimum']}")
        if "maximum" in schema and value > schema["maximum"]:
            raise ValueError(f"{path} must be <= {schema['maximum']}")
        if "exclusiveMinimum" in schema and value <= schema["exclusiveMinimum"]:
            raise ValueError(f"{path} must be > {schema['exclusiveMinimum']}")


def _sqlite_read_only_authorizer(
    action: int, _arg1: str | None, _arg2: str | None, _dbname: str | None, _source: str | None
) -> int:
    return sqlite3.SQLITE_OK if action in _ALLOWED_SQLITE_AUTH_ACTIONS else sqlite3.SQLITE_DENY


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
                "timeout_sec": {"type": "number", "exclusiveMinimum": 0, "maximum": 600},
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

_TOOL_MAP: dict[str, dict[str, Any]] = {tool["name"]: tool for tool in TOOL_DEFINITIONS}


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

    def _contain_socket_path(self, raw_path: str) -> Path:
        if not isinstance(raw_path, str) or not raw_path or "\x00" in raw_path:
            raise ValueError("socket_path must be a non-empty string without NUL bytes")
        candidate = Path(raw_path)
        if not candidate.is_absolute():
            raise ValueError("socket_path must be absolute")
        rt_dir = (self.runtime_dir if self.runtime_dir is not None else default_runtime_dir()).resolve()
        rt_st = os.stat(rt_dir)
        if not stat.S_ISDIR(rt_st.st_mode):
            raise ValueError(f"runtime dir is not a directory: {rt_dir}")
        if rt_st.st_uid != os.getuid():
            raise ValueError(f"runtime dir is not owned by current user: {rt_dir}")
        if (rt_st.st_mode & 0o002) != 0:
            raise ValueError(f"runtime dir must not be world-writable: {rt_dir}")
        try:
            parent_resolved = candidate.parent.resolve(strict=True)
            resolved_candidate = parent_resolved / candidate.name
            resolved_candidate.relative_to(rt_dir)
        except (OSError, ValueError) as exc:
            raise ValueError(f"socket path outside runtime dir {rt_dir}: {candidate}") from exc
        st = os.lstat(resolved_candidate)
        if stat.S_ISLNK(st.st_mode):
            raise ValueError(f"refusing symlink socket path: {candidate}")
        if not stat.S_ISSOCK(st.st_mode):
            raise ValueError(f"path is not a unix socket: {candidate}")
        if st.st_uid != os.getuid():
            raise ValueError(f"socket is not owned by current user: {candidate}")
        return resolved_candidate

    def _build_experiment_cmd(self, args: dict[str, Any], *, dry_run: bool) -> list[str]:
        app = _check_cli_token(args["app"], "app")
        profile = _check_cli_token(args.get("trace_profile", "overview"), "trace_profile")
        cmd = [
            "bash",
            str(self.repo_root / "scripts" / "run_python.sh"),
            str(self.repo_root / "scripts" / "run_apps" / "run_experiment.py"),
            "run",
            app,
            "--trace-profile",
            profile,
        ]
        if dry_run:
            cmd.append("--trace-dry-run")
        raw_triggers = args.get("trace_trigger")
        if raw_triggers is not None:
            if not isinstance(raw_triggers, list):
                raise ValueError("trace_trigger must be a list of strings")
            for trig in raw_triggers:
                cmd.extend(["--trace-trigger", _check_cli_token(trig, "trace_trigger")])
        if args.get("trace_sidecar") is not None:
            sidecar_mode = _check_cli_token(args["trace_sidecar"], "trace_sidecar")
            if sidecar_mode not in _ALLOWED_SIDECAR_MODES:
                raise ValueError(f"unsupported trace_sidecar mode: {sidecar_mode!r}")
            cmd.extend(["--trace-sidecar", sidecar_mode])
        if args.get("trace_sidecar_template") is not None:
            cmd.extend([
                "--trace-sidecar-template",
                _check_cli_token(args["trace_sidecar_template"], "trace_sidecar_template"),
            ])
        if args.get("trace_sidecar_window") is not None:
            cmd.extend(["--trace-sidecar-window", str(int(args["trace_sidecar_window"]))])
        if args.get("trace_sidecar_post_ms") is not None:
            cmd.extend(["--trace-sidecar-post-ms", str(int(args["trace_sidecar_post_ms"]))])
        if args.get("trace_require_fire"):
            cmd.append("--trace-require-fire")
        if args.get("timeout_sec") is not None:
            timeout_sec = args["timeout_sec"]
            if (isinstance(timeout_sec, bool)
                    or not isinstance(timeout_sec, (int, float))
                    or not math.isfinite(timeout_sec)
                    or timeout_sec <= 0
                    or timeout_sec > 600):
                raise ValueError("timeout_sec must be finite and in (0, 600]")
            cmd.extend(["--timeout", str(float(timeout_sec))])
        return cmd

    def _attempt_receipt_metadata(self, artifact_dir: Path) -> tuple[str, dict[str, Any], bool | None, dict[str, str | None]]:
        qualification = "unknown"
        loss: dict[str, Any] = {}
        pretrigger_active: bool | None = None
        digests: dict[str, str | None] = {}
        manifest_path = artifact_dir / "trace-manifest.json"
        if manifest_path.exists() or manifest_path.is_symlink():
            resolved_manifest = _contain_path(manifest_path, self.allowed_roots)
            if resolved_manifest.is_file():
                digests["trace-manifest.json"] = _sha256_file(resolved_manifest)
                try:
                    manifest = json.loads(resolved_manifest.read_text(encoding="utf-8"))
                    q = manifest.get("qualification", {})
                    if isinstance(q, dict):
                        qualification = "qualified" if q.get("required_trace_qualified") else str(q.get("status", "unqualified"))
                    sidecar = manifest.get("sidecar")
                    if isinstance(sidecar, dict):
                        pretrigger_active = sidecar.get("pretrigger_recorder_active")
                except (OSError, json.JSONDecodeError):
                    qualification = "unreadable_manifest"
        receipt_path = artifact_dir / "trace-receipt.json"
        if receipt_path.exists() or receipt_path.is_symlink():
            resolved_receipt = _contain_path(receipt_path, self.allowed_roots)
            if resolved_receipt.is_file():
                digests["trace-receipt.json"] = _sha256_file(resolved_receipt)
                try:
                    receipt = json.loads(resolved_receipt.read_text(encoding="utf-8"))
                    if isinstance(receipt.get("loss"), dict):
                        loss = receipt["loss"]
                    if qualification == "unknown":
                        qualification = str(receipt.get("status", "unknown"))
                except (OSError, json.JSONDecodeError):
                    pass
        return qualification, loss, pretrigger_active, digests

    def call_tool(self, name: str, args: dict[str, Any]) -> dict[str, Any]:
        tool_def = _TOOL_MAP.get(name)
        if tool_def is None:
            raise ValueError(f"unknown tool: {name}")
        if not isinstance(args, dict):
            raise ValueError("tool arguments must be an object")
        _validate_schema_value(args, tool_def["inputSchema"], "arguments")

        if name == "trace_list_sessions":
            sessions = discover_sessions(self.runtime_dir)
            return _envelope(sessions, qualification="live", clock_domain="host-monotonic")

        if name == "trace_status":
            sock = self._contain_socket_path(args["socket_path"])
            with ControlClient(sock) as client:
                st = client.status()
            return _envelope(st, qualification="live", clock_domain="host-monotonic")

        if name == "trace_arm_triggers":
            sock = self._contain_socket_path(args["socket_path"])
            with ControlClient(sock) as client:
                res = client.arm_triggers(
                    rules=args.get("rules"),
                    rules_text=args.get("rules_text"),
                )
            return _envelope(res, qualification="live", clock_domain="host-monotonic")

        if name == "trace_disarm_triggers":
            sock = self._contain_socket_path(args["socket_path"])
            with ControlClient(sock) as client:
                res = client.disarm_triggers()
            return _envelope(res, qualification="live", clock_domain="host-monotonic")

        if name == "trace_fire_now":
            sock = self._contain_socket_path(args["socket_path"])
            with ControlClient(sock) as client:
                res = client.fire_now(
                    duration_ms=int(args.get("duration_ms", 5000)),
                    post_trigger_ms=int(args.get("post_trigger_ms", 1000)),
                    actions=args.get("actions"),
                    reason=str(args.get("reason", "mcp_manual")),
                )
            return _envelope(res, qualification="live", clock_domain="host-monotonic")

        if name == "trace_stop_capture":
            sock = self._contain_socket_path(args["socket_path"])
            with ControlClient(sock) as client:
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
            if not math.isfinite(timeout_sec) or timeout_sec <= 0 or timeout_sec > 600:
                raise ValueError("timeout_sec must be finite and in (0, 600]")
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
            uri = f"file:{urllib.parse.quote(str(db_path))}?mode=ro&immutable=1"
            conn = sqlite3.connect(uri, uri=True, timeout=MAX_SQL_TIMEOUT_SEC)
            try:
                conn.execute("PRAGMA query_only = ON")
                conn.set_authorizer(_sqlite_read_only_authorizer)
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
            sql = _validate_read_only_sql(str(args["sql"]), allow_explain=False)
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
            if not (sidecar_receipt_path.exists() or sidecar_receipt_path.is_symlink()):
                alt = Path(str(trace_path) + ".sidecar-receipt.json")
                if alt.exists() or alt.is_symlink():
                    sidecar_receipt_path = alt
            digests: dict[str, str | None] = {}
            sidecar_receipt: dict[str, Any] | None = None
            pretrig: bool | None = None
            qual = "unknown"
            if sidecar_receipt_path.exists() or sidecar_receipt_path.is_symlink():
                resolved_sc = _contain_path(sidecar_receipt_path, self.allowed_roots)
                if resolved_sc.is_file():
                    digests[resolved_sc.name] = _sha256_file(resolved_sc)
                    sidecar_receipt = json.loads(resolved_sc.read_text(encoding="utf-8"))
                    qual = str(sidecar_receipt.get("status", "unknown"))
                    pretrig = sidecar_receipt.get("pretrigger_recorder_active")
            runs: list[dict[str, Any]] = []
            if toc_path.exists() or toc_path.is_symlink():
                resolved_toc = _contain_path(toc_path, self.allowed_roots)
                if resolved_toc.is_file():
                    digests[resolved_toc.name] = _sha256_file(resolved_toc)
                    runs = _parse_toc_schemas(resolved_toc)
            return _envelope(
                {"trace_path": str(trace_path), "runs": runs, "sidecar_receipt": sidecar_receipt},
                qualification=qual,
                clock_domain="xctrace-relative",
                pretrigger_recorder_active=pretrig,
                artifact_digests=digests,
            )

        if name == "trace_read_flight":
            flight_path = _contain_path(args["flight_path"], self.allowed_roots)
            if not flight_path.is_file():
                raise ValueError(f"flight path is not a regular file: {flight_path}")
            if flight_path.suffix != ".flight":
                raise ValueError(f"flight path must have .flight extension: {flight_path}")
            file_size = flight_path.stat().st_size
            if file_size > MAX_FLIGHT_BYTES:
                raise ValueError(f"flight file exceeds {MAX_FLIGHT_BYTES} byte limit: {file_size}")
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
                path = _contain_path(attempt_dir / "trace-manifest.json", self.allowed_roots)
                return path.read_text(encoding="utf-8")
            receipts: dict[str, Any] = {}
            for key, fname in (("perfetto", "trace-receipt.json"), ("sidecar", "sidecar-receipt.json")):
                fpath = attempt_dir / fname
                if fpath.exists() or fpath.is_symlink():
                    resolved = _contain_path(fpath, self.allowed_roots)
                    if resolved.is_file():
                        receipts[key] = json.loads(resolved.read_text(encoding="utf-8"))
            return json.dumps(receipts, indent=2, sort_keys=True)
        raise ValueError(f"unknown resource URI: {uri}")

    def handle_message(self, msg: dict[str, Any]) -> dict[str, Any] | None:
        method = msg.get("method")
        msg_id = msg.get("id")
        raw_params = msg.get("params")
        if method == "notifications/initialized" or msg_id is None:
            return None
        if raw_params is not None and not isinstance(raw_params, dict):
            return {"jsonrpc": "2.0", "id": msg_id, "error": {"code": -32602, "message": "params must be an object"}}
        params = raw_params or {}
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


def _read_exact_bytes(stream: Any, length: int) -> bytes:
    chunks: list[bytes] = []
    remaining = length
    while remaining > 0:
        piece = stream.read(remaining)
        if not piece:
            break
        chunks.append(piece)
        remaining -= len(piece)
    return b"".join(chunks)


def _read_stdio_message(stream: Any) -> tuple[dict[str, Any] | None, bool]:
    """Read either NDJSON or Content-Length framed JSON-RPC message from stdin."""
    first = stream.readline(MAX_MCP_MESSAGE_BYTES + 1)
    if not first:
        return None, False
    stripped = first.strip()
    while not stripped:
        first = stream.readline(MAX_MCP_MESSAGE_BYTES + 1)
        if not first:
            return None, False
        stripped = first.strip()
    if stripped[:1] in (b"{", b"["):
        if len(stripped) > MAX_MCP_MESSAGE_BYTES:
            raise ValueError(f"NDJSON message exceeds {MAX_MCP_MESSAGE_BYTES} byte limit")
        return json.loads(stripped.decode("utf-8")), False

    content_length: int | None = None
    header_line: bytes = first
    for _ in range(MAX_MCP_HEADER_LINES):
        if len(header_line) > MAX_MCP_HEADER_LINE_BYTES:
            raise ValueError("JSON-RPC header line exceeds limit")
        if header_line in (b"\r\n", b"\n"):
            break
        if b":" not in header_line:
            raise ValueError("malformed JSON-RPC header line")
        key_raw, val_raw = header_line.split(b":", 1)
        key = key_raw.strip().lower()
        val = val_raw.strip()
        if key == b"content-length":
            if content_length is not None:
                raise ValueError("duplicate Content-Length header")
            if not val or not re.fullmatch(rb"[0-9]+", val):
                raise ValueError("invalid Content-Length header")
            parsed_len = int(val.decode("ascii"))
            if parsed_len <= 0 or parsed_len > MAX_MCP_MESSAGE_BYTES:
                raise ValueError(f"Content-Length out of range (1..{MAX_MCP_MESSAGE_BYTES}): {parsed_len}")
            content_length = parsed_len
        header_line = stream.readline(MAX_MCP_HEADER_LINE_BYTES + 1)
        if not header_line:
            raise ValueError("unterminated JSON-RPC headers")
    else:
        raise ValueError("too many JSON-RPC header lines")
    if content_length is None:
        raise ValueError("missing Content-Length header")
    body = _read_exact_bytes(stream, content_length)
    if not body:
        return None, True
    if len(body) != content_length:
        raise ValueError("truncated framed JSON-RPC body")
    return json.loads(body.decode("utf-8")), True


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
