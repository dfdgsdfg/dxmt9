#!/usr/bin/env python3
"""NDJSON client for the engine AF_UNIX control plane (dxmt9.trace.control.v1)."""
from __future__ import annotations

import json
import os
import select
import socket
import stat
import time
from collections import deque
from pathlib import Path
from typing import Any, Iterator

SCHEMA_CONTROL = "dxmt9.trace.control.v1"
MAX_LINE_BYTES = 16 * 1024
SUN_PATH_LIMIT_BYTES = 103


class ControlError(RuntimeError):
    """Raised on control-socket transport, framing, or command errors."""


def default_runtime_dir() -> Path:
    override = os.environ.get("DXMT9_TRACE_RUNTIME_DIR")
    if override:
        return Path(override)
    return Path(f"/tmp/dxmt9-ctl-{os.getuid()}")


def run_control_socket_path(run_id: str, runtime_dir: str | Path | None = None) -> Path:
    """Return the bounded per-run AF_UNIX control socket path."""
    root = Path(runtime_dir) if runtime_dir is not None else default_runtime_dir()
    return root / f"r-{run_id[:12]}.sock"


def _validate_socket_path(path: Path) -> None:
    raw = str(path)
    if len(raw.encode("utf-8")) > SUN_PATH_LIMIT_BYTES:
        raise ControlError(f"socket path exceeds sun_path limit ({SUN_PATH_LIMIT_BYTES} bytes): {raw}")
    if path.is_symlink():
        raise ControlError(f"refusing symlink socket path: {raw}")


class ControlClient:
    """Bounded AF_UNIX NDJSON client buffering out-of-order push events."""

    def __init__(self, socket_path: str | Path, timeout: float = 5.0) -> None:
        self.socket_path = Path(socket_path)
        self.timeout = timeout
        self._sock: socket.socket | None = None
        self._recv_buf = bytearray()
        self._pending_events: deque[dict[str, Any]] = deque(maxlen=256)
        self._next_id = 1

    def __enter__(self) -> ControlClient:
        self.connect()
        return self

    def __exit__(self, *_: object) -> None:
        self.close()

    def connect(self) -> None:
        _validate_socket_path(self.socket_path)
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.settimeout(self.timeout)
        try:
            sock.connect(str(self.socket_path))
        except OSError as exc:
            sock.close()
            raise ControlError(f"failed to connect to {self.socket_path}: {exc}") from exc
        self._sock = sock

    @property
    def is_closed(self) -> bool:
        return self._sock is None

    def close(self) -> None:
        if self._sock is not None:
            try:
                self._sock.close()
            finally:
                self._sock = None

    def _read_message(self, timeout: float | None) -> dict[str, Any] | None:
        if self._sock is None:
            return None
        deadline = None if timeout is None else time.monotonic() + max(0.0, timeout)
        while True:
            nl = self._recv_buf.find(b"\n")
            if nl != -1:
                if nl > MAX_LINE_BYTES:
                    raise ControlError("control message exceeded 16 KiB line limit")
                line = bytes(self._recv_buf[:nl])
                del self._recv_buf[: nl + 1]
                if not line:
                    continue
                try:
                    obj = json.loads(line.decode("utf-8"))
                except (UnicodeDecodeError, json.JSONDecodeError) as exc:
                    raise ControlError(f"malformed NDJSON from server: {exc}") from exc
                if not isinstance(obj, dict):
                    raise ControlError("control message must be a JSON object")
                return obj
            if deadline is not None:
                remaining = deadline - time.monotonic()
                if remaining <= 0.0:
                    return None
            else:
                remaining = None
            try:
                ready, _, _ = select.select([self._sock], [], [], remaining)
                if not ready:
                    return None
                chunk = self._sock.recv(4096)
            except OSError as exc:
                self.close()
                raise ControlError(f"control socket read failed: {exc}") from exc
            if not chunk:
                self.close()
                return None
            self._recv_buf.extend(chunk)
            if len(self._recv_buf) > MAX_LINE_BYTES + 1 and b"\n" not in self._recv_buf:
                raise ControlError("control stream exceeded 16 KiB line limit without newline")

    def request(self, req_type: str, *, timeout: float | None = None, **fields: Any) -> dict[str, Any]:
        if self._sock is None:
            raise ControlError("control client is not connected")
        req_id = self._next_id
        self._next_id += 1
        payload: dict[str, Any] = {"schema": SCHEMA_CONTROL, "id": req_id, "type": req_type}
        payload.update(fields)
        encoded = (json.dumps(payload, separators=(",", ":")) + "\n").encode("utf-8")
        if len(encoded) - 1 > MAX_LINE_BYTES:
            raise ControlError("outbound request exceeds 16 KiB limit")
        try:
            self._sock.sendall(encoded)
        except OSError as exc:
            raise ControlError(f"failed to send {req_type}: {exc}") from exc

        wait_timeout = self.timeout if timeout is None else timeout
        deadline = time.monotonic() + max(0.0, wait_timeout)
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0.0:
                raise ControlError(f"timeout waiting for response to {req_type}")
            msg = self._read_message(remaining)
            if msg is None:
                if self.is_closed:
                    raise ControlError(f"EOF waiting for response to {req_type}")
                raise ControlError(f"timeout waiting for response to {req_type}")
            if msg.get("type") == "response" and msg.get("id") == req_id:
                if not msg.get("ok"):
                    raise ControlError(str(msg.get("error", "control command failed")))
                return msg
            self._pending_events.append(msg)

    def hello(self, *, timeout: float | None = None) -> dict[str, Any]:
        return self.request("hello", timeout=timeout)

    def status(self, *, timeout: float | None = None) -> dict[str, Any]:
        return self.request("status", timeout=timeout)

    def arm_triggers(
        self,
        *,
        rules: list[dict[str, Any]] | None = None,
        rules_text: str | None = None,
        timeout: float | None = None,
    ) -> dict[str, Any]:
        if rules_text is not None:
            return self.request("arm_triggers", timeout=timeout, rules_text=rules_text)
        if rules is not None:
            return self.request("arm_triggers", timeout=timeout, rules=rules)
        raise ControlError("arm_triggers requires rules or rules_text")

    def disarm_triggers(self, *, timeout: float | None = None) -> dict[str, Any]:
        return self.request("disarm_triggers", timeout=timeout)

    def fire_now(
        self,
        *,
        duration_ms: int = 5000,
        post_trigger_ms: int = 1000,
        actions: list[str] | None = None,
        reason: str = "manual",
        timeout: float | None = None,
    ) -> dict[str, Any]:
        fields: dict[str, Any] = {
            "duration_ms": int(duration_ms),
            "post_trigger_ms": int(post_trigger_ms),
            "reason": str(reason),
        }
        if actions is not None:
            fields["actions"] = list(actions)
        return self.request("fire_now", timeout=timeout, **fields)

    def stop_capture(self, *, timeout: float | None = None) -> dict[str, Any]:
        return self.request("stop_capture", timeout=timeout)

    def dump_flight(self, *, label: str = "control_cli", timeout: float | None = None) -> dict[str, Any]:
        return self.request("dump_flight", timeout=timeout, label=label)

    def set_external_state(self, state: str, *, timeout: float | None = None) -> dict[str, Any]:
        return self.request("set_external_state", timeout=timeout, state=state)

    def next_event(self, timeout: float = 0.5) -> dict[str, Any] | None:
        if self._pending_events:
            return self._pending_events.popleft()
        return self._read_message(timeout)

    def iter_events(self, *, poll_timeout: float = 0.5) -> Iterator[dict[str, Any]]:
        while True:
            event = self.next_event(timeout=poll_timeout)
            if event is not None:
                yield event
            elif self._sock is None:
                return


def discover_sessions(
    runtime_dir: str | Path | None = None,
    *,
    timeout: float = 1.0,
) -> list[dict[str, Any]]:
    """Discover live dxmt9 control sockets inside the private runtime directory."""
    root = Path(runtime_dir) if runtime_dir is not None else default_runtime_dir()
    if not root.exists() or root.is_symlink() or not root.is_dir():
        return []
    sessions: list[dict[str, Any]] = []
    for entry in sorted(root.iterdir()):
        try:
            st = entry.lstat()
        except OSError:
            continue
        if stat.S_ISLNK(st.st_mode) or not stat.S_ISSOCK(st.st_mode):
            continue
        try:
            with ControlClient(entry, timeout=timeout) as client:
                hello = client.hello(timeout=timeout)
                sessions.append({
                    "socket_path": str(entry),
                    "pid": hello.get("pid"),
                    "process_start_id": hello.get("process_start_id"),
                    "exe_basename": hello.get("exe_basename"),
                    "version": hello.get("version"),
                    "perfetto_compiled": hello.get("perfetto_compiled"),
                })
        except ControlError:
            continue
    return sessions
