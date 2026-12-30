#!/usr/bin/env python3
"""Out-of-process xctrace sidecar driven by dxmt9.trace.control.v1 events.

Supports:
  - attach-on-trigger: wait idle for trigger_fired, then run xctrace --time-limit.
  - window-pretrigger: pre-run xctrace --window, wait post_trigger_ms after
    trigger_fired, then send SIGINT for clean trim/save.
"""
from __future__ import annotations

import argparse
import ctypes
import hashlib
import json
import os
import select
import shutil
import signal
import subprocess
import sys
import threading
import time
import uuid
from dataclasses import asdict, dataclass
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Callable

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from scripts.tracing import tracing_store  # noqa: E402
from scripts.tracing.control_client import ControlClient, ControlError  # noqa: E402

SCHEMA_SIDECAR_RECEIPT = "dxmt9.sidecar.receipt.v1"
DEFAULT_MIN_FREE_MB = 4096
SYSTEM_WIDE_TEMPLATES = frozenset({"Metal System Trace"})


def _utc_now() -> str:
    return datetime.now(timezone.utc).isoformat()


def _artifact_digest(path: Path) -> tuple[str, str]:
    if not path.exists():
        return "", ""
    digest, _size, digest_kind = tracing_store.artifact_identity(path)
    return digest, digest_kind


def _sha256_path(path: Path) -> str:
    digest, _digest_kind = _artifact_digest(path)
    return digest


class _DarwinNotifyWaiter:
    """Wait on a Darwin notify(3) name via notify_register_file_descriptor."""

    def __init__(self, name: str) -> None:
        self._lib: Any = None
        self._token = ctypes.c_int(0)
        self._fd = -1
        self._registered = False
        if sys.platform != "darwin":
            return
        try:
            lib = ctypes.CDLL("/usr/lib/libSystem.B.dylib")
            lib.notify_register_file_descriptor.argtypes = [
                ctypes.c_char_p,
                ctypes.POINTER(ctypes.c_int),
                ctypes.c_int,
                ctypes.POINTER(ctypes.c_int),
            ]
            lib.notify_register_file_descriptor.restype = ctypes.c_uint32
            lib.notify_cancel.argtypes = [ctypes.c_int]
            lib.notify_cancel.restype = ctypes.c_uint32
            fd_out = ctypes.c_int(-1)
            rc = lib.notify_register_file_descriptor(
                name.encode("utf-8"), ctypes.byref(fd_out), 0, ctypes.byref(self._token)
            )
            if rc == 0 and fd_out.value >= 0:
                self._lib = lib
                self._fd = fd_out.value
                self._registered = True
        except OSError:
            self._registered = False

    @property
    def active(self) -> bool:
        return self._registered

    def wait_once(self, timeout_sec: float) -> bool:
        if not self._registered:
            return False
        ready, _, _ = select.select([self._fd], [], [], max(0.0, timeout_sec))
        if not ready:
            return False
        try:
            os.read(self._fd, 4)
        except OSError:
            pass
        return True

    def close(self) -> None:
        if self._registered and self._lib is not None:
            try:
                self._lib.notify_cancel(self._token.value)
            finally:
                self._registered = False
                self._fd = -1


def _atomic_write_json(path: Path, payload: dict[str, Any]) -> None:
    if path.exists():
        raise FileExistsError(f"refusing to overwrite sidecar receipt: {path}")
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(f".{path.name}.{uuid.uuid4().hex}.tmp")
    try:
        tmp.write_text(json.dumps(payload, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        os.link(tmp, path)
    finally:
        try:
            tmp.unlink()
        except FileNotFoundError:
            pass


def _terminate_group(proc: subprocess.Popen[bytes], sig: signal.Signals) -> None:
    try:
        os.killpg(proc.pid, sig)
    except OSError:
        try:
            proc.send_signal(sig)
        except OSError:
            pass


def _free_mb(path: Path) -> int:
    probe = path if path.exists() else path.parent
    while not probe.exists() and probe != probe.parent:
        probe = probe.parent
    return shutil.disk_usage(probe).free // (1024 * 1024)


def preflight_xctrace(
    *,
    xctrace_cmd: tuple[str, ...] = ("xcrun", "xctrace"),
    template: str = "Time Profiler",
    output_path: Path | None = None,
    min_free_mb: int = DEFAULT_MIN_FREE_MB,
    check_templates: bool = True,
) -> dict[str, Any]:
    """Validate Xcode xctrace availability, template, output path, and disk budget."""
    errors: list[str] = []
    version_text = ""
    try:
        res = subprocess.run([*xctrace_cmd, "version"], capture_output=True, text=True, timeout=15)
        if res.returncode != 0:
            errors.append(f"xctrace version failed (rc={res.returncode}): {res.stderr.strip()}")
        else:
            version_text = (res.stdout or res.stderr).strip()
    except (OSError, subprocess.SubprocessError) as exc:
        errors.append(f"xctrace unavailable: {exc}")

    template_ok = not check_templates
    if not errors and check_templates:
        try:
            res = subprocess.run([*xctrace_cmd, "list", "templates"], capture_output=True, text=True, timeout=15)
            if res.returncode == 0:
                lines = [ln.strip() for ln in res.stdout.splitlines() if ln.strip()]
                if any(template == ln or template in ln for ln in lines):
                    template_ok = True
                else:
                    errors.append(f"template not found: {template}")
            else:
                errors.append(f"xctrace list templates failed (rc={res.returncode}): {res.stderr.strip()}")
        except (OSError, subprocess.SubprocessError) as exc:
            errors.append(f"xctrace template query failed: {exc}")

    free_mb = None
    if output_path is not None:
        if output_path.exists():
            errors.append(f"output trace already exists: {output_path}")
        free_mb = _free_mb(output_path)
        if min_free_mb > 0 and free_mb < min_free_mb:
            errors.append(f"insufficient disk space: {free_mb} MiB free < {min_free_mb} MiB required")

    return {
        "ok": not errors,
        "errors": errors,
        "xctrace_version": version_text,
        "template": template,
        "template_ok": template_ok,
        "target_mode": "all-processes" if template in SYSTEM_WIDE_TEMPLATES else "attach",
        "free_mb": free_mb,
        "min_free_mb": min_free_mb,
    }


@dataclass(frozen=True)
class SidecarConfig:
    socket_path: Path
    output_trace: Path
    receipt_path: Path
    mode: str = "attach-on-trigger"
    template: str = "Time Profiler"
    window_sec: int = 10
    post_trigger_ms: int = 1000
    duration_ms: int = 5000
    save_timeout_sec: float = 30.0
    connect_timeout_sec: float = 20.0
    startup_grace_sec: float = 0.5
    min_free_mb: int = DEFAULT_MIN_FREE_MB
    xctrace_cmd: tuple[str, ...] = ("xcrun", "xctrace")
    notify_name: str | None = None
    export_toc: bool = True
    check_templates: bool = True
    run_id: str = ""
    attempt_id: str = ""
    require_fire: bool = False


def build_record_command(
    config: SidecarConfig,
    target_pid: int,
    *,
    duration_ms: int | None = None,
    notify_name: str | None = None,
) -> list[str]:
    cmd = [*config.xctrace_cmd, "record", "--template", config.template]
    if config.template in SYSTEM_WIDE_TEMPLATES:
        cmd.append("--all-processes")
    else:
        cmd.extend(["--attach", str(target_pid)])
    if config.mode == "window-pretrigger":
        cmd.extend(["--window", f"{config.window_sec}s"])
        if notify_name:
            cmd.extend(["--notify-tracing-started", notify_name])
    else:
        eff_ms = max(100, int(duration_ms if duration_ms is not None else config.duration_ms))
        cmd.extend(["--time-limit", f"{eff_ms}ms"])
    cmd.extend(["--no-prompt", "--output", str(config.output_trace)])
    return cmd


def _connect_with_retry(
    socket_path: Path,
    timeout_sec: float,
    *,
    stop_event: threading.Event | None = None,
) -> ControlClient | None:
    deadline = time.monotonic() + max(0.2, timeout_sec)
    last_err: Exception | None = None
    while time.monotonic() < deadline:
        if stop_event is not None and stop_event.is_set():
            return None
        client = ControlClient(socket_path, timeout=2.0)
        try:
            client.connect()
            return client
        except ControlError as exc:
            last_err = exc
            time.sleep(0.1)
    if stop_event is not None and stop_event.is_set():
        return None
    raise ControlError(f"control socket never became ready ({socket_path}): {last_err}")


def _safe_set_external_state(client: ControlClient | None, state: str) -> None:
    if client is None:
        return
    try:
        client.set_external_state(state, timeout=1.5)
    except ControlError:
        pass


def _export_toc(config: SidecarConfig, stderr_log: Path) -> tuple[bool, Path | None]:
    if not config.export_toc or not config.output_trace.exists():
        return False, None
    toc_path = Path(str(config.output_trace) + ".toc.xml")
    try:
        res = subprocess.run(
            [*config.xctrace_cmd, "export", "--input", str(config.output_trace), "--toc"],
            capture_output=True,
            timeout=30,
        )
    except (OSError, subprocess.SubprocessError) as exc:
        with stderr_log.open("ab") as fp:
            fp.write(f"\ntoc export failed: {exc}\n".encode("utf-8"))
        return False, None
    if res.returncode != 0:
        with stderr_log.open("ab") as fp:
            fp.write(res.stderr)
        return False, None
    toc_path.write_bytes(res.stdout)
    return True, toc_path


def _terminate_and_reap(proc: subprocess.Popen[bytes], *, sigint_timeout: float = 3.0) -> None:
    if proc.poll() is not None:
        return
    _terminate_group(proc, signal.SIGINT)
    try:
        proc.wait(timeout=sigint_timeout)
        return
    except subprocess.TimeoutExpired:
        pass
    _terminate_group(proc, signal.SIGTERM)
    try:
        proc.wait(timeout=2.0)
        return
    except subprocess.TimeoutExpired:
        pass
    _terminate_group(proc, signal.SIGKILL)
    try:
        proc.wait(timeout=2.0)
    except subprocess.TimeoutExpired:
        pass


def run_sidecar(
    config: SidecarConfig,
    *,
    stop_event: threading.Event | None = None,
    on_recorder_pgid: Callable[[int | None], None] | None = None,
) -> dict[str, Any]:
    """Execute one bounded sidecar session and publish dxmt9.sidecar.receipt.v1."""
    if config.mode not in ("attach-on-trigger", "window-pretrigger"):
        raise ValueError(f"unsupported sidecar mode: {config.mode!r}")
    if config.mode == "window-pretrigger":
        if config.window_sec <= 0:
            raise ValueError("window_sec must be positive")
        if config.post_trigger_ms < 0 or config.post_trigger_ms >= config.window_sec * 1000:
            raise ValueError("post_trigger_ms must satisfy 0 <= post_trigger_ms < window_sec * 1000")

    stderr_path = Path(str(config.output_trace) + ".xctrace.stderr.log")
    receipt: dict[str, Any] = {
        "schema": SCHEMA_SIDECAR_RECEIPT,
        "run_id": config.run_id,
        "attempt_id": config.attempt_id,
        "started_at": _utc_now(),
        "completed_at": None,
        "mode": config.mode,
        "template": config.template,
        "target_mode": "all-processes" if config.template in SYSTEM_WIDE_TEMPLATES else "attach",
        "window_sec": config.window_sec if config.mode == "window-pretrigger" else None,
        "post_trigger_ms": config.post_trigger_ms if config.mode == "window-pretrigger" else None,
        "pretrigger_recorder_active": config.mode == "window-pretrigger",
        "status": "failed",
        "trigger_outcome": "failed",
        "collector_status": "failed",
        "reason": None,
        "preflight": None,
        "target": None,
        "fired_trigger": None,
        "recorder_returncode": None,
        "recorder_signal": None,
        "xctrace_stderr": str(stderr_path),
        "output_trace": str(config.output_trace),
        "output_trace_sha256": None,
        "output_trace_digest_kind": None,
        "toc_path": None,
        "toc_sha256": None,
    }

    preflight = preflight_xctrace(
        xctrace_cmd=config.xctrace_cmd,
        template=config.template,
        output_path=config.output_trace,
        min_free_mb=config.min_free_mb,
        check_templates=config.check_templates,
    )
    receipt["preflight"] = preflight
    if not preflight["ok"]:
        receipt["reason"] = "; ".join(preflight["errors"])
        receipt["completed_at"] = _utc_now()
        _atomic_write_json(config.receipt_path, receipt)
        return receipt

    client: ControlClient | None = None
    proc: subprocess.Popen[bytes] | None = None
    stderr_fp = None
    notify_waiter: _DarwinNotifyWaiter | None = None
    try:
        client = _connect_with_retry(
            config.socket_path, config.connect_timeout_sec, stop_event=stop_event
        )
        if client is None:
            receipt["trigger_outcome"] = "not_fired"
            receipt["collector_status"] = "skipped"
            receipt["status"] = "failed" if config.require_fire else "not_fired"
            receipt["reason"] = "trigger_not_fired"
            return receipt
        hello = client.hello(timeout=2.0)
        target_pid = int(hello["pid"])
        receipt["target"] = {
            "pid": target_pid,
            "process_start_id": hello.get("process_start_id"),
            "exe_basename": hello.get("exe_basename"),
            "socket_path": str(config.socket_path),
        }

        config.output_trace.parent.mkdir(parents=True, exist_ok=True)
        stderr_fp = stderr_path.open("wb")
        notify_name = config.notify_name
        startup_aborted = False
        if config.mode == "window-pretrigger":
            if not notify_name:
                notify_name = f"com.dxmt9.xctrace.started.{os.getpid()}.{target_pid}"
            notify_waiter = _DarwinNotifyWaiter(notify_name)
            cmd = build_record_command(config, target_pid, notify_name=notify_name)
            proc = subprocess.Popen(
                cmd,
                stdout=subprocess.DEVNULL,
                stderr=stderr_fp,
                start_new_session=True,
            )
            if on_recorder_pgid is not None:
                on_recorder_pgid(proc.pid)
            if notify_waiter.active:
                startup_deadline = time.monotonic() + max(5.0, config.startup_grace_sec)
                notified = False
                while time.monotonic() < startup_deadline:
                    if stop_event is not None and stop_event.is_set():
                        startup_aborted = True
                        break
                    if proc.poll() is not None:
                        raise RuntimeError(f"xctrace exited early during window startup (rc={proc.returncode})")
                    if notify_waiter.wait_once(0.05):
                        notified = True
                        break
                notify_waiter.close()
                notify_waiter = None
                if not startup_aborted and not notified and proc.poll() is not None:
                    raise RuntimeError(f"xctrace exited early during window startup (rc={proc.returncode})")
            else:
                grace_end = time.monotonic() + max(0.05, config.startup_grace_sec)
                while time.monotonic() < grace_end:
                    if stop_event is not None and stop_event.is_set():
                        startup_aborted = True
                        break
                    if proc.poll() is not None:
                        raise RuntimeError(f"xctrace exited early during window startup (rc={proc.returncode})")
                    time.sleep(0.05)
            if not startup_aborted:
                _safe_set_external_state(client, "armed_window")

        fired_event: dict[str, Any] | None = None
        saw_exit = startup_aborted
        while not startup_aborted:
            if stop_event is not None and stop_event.is_set():
                saw_exit = True
                break
            if proc is not None and proc.poll() is not None:
                raise RuntimeError(f"window xctrace exited before trigger (rc={proc.returncode})")
            try:
                event = client.next_event(timeout=0.2)
            except ControlError:
                saw_exit = True
                break
            if event is None:
                if client.is_closed:
                    saw_exit = True
                    break
                continue
            ev_type = event.get("type")
            if ev_type == "trigger_fired":
                fired_event = event.get("fire") or event
                receipt["fired_trigger"] = fired_event
                receipt["trigger_outcome"] = "fired"
                break
            if ev_type == "process_exiting":
                saw_exit = True
                break

        if fired_event is None:
            receipt["trigger_outcome"] = "not_fired"
            if proc is not None and proc.poll() is None:
                receipt["recorder_signal"] = int(signal.SIGINT)
                _terminate_and_reap(proc, sigint_timeout=min(10.0, config.save_timeout_sec))
                receipt["recorder_returncode"] = proc.returncode
            if on_recorder_pgid is not None:
                on_recorder_pgid(None)
            _safe_set_external_state(client, "idle")
            receipt["collector_status"] = "skipped"
            receipt["status"] = "failed" if config.require_fire else "not_fired"
            receipt["reason"] = "trigger_not_fired" if (saw_exit or stop_event is not None) else "no_trigger"
        elif config.mode == "attach-on-trigger":
            free_now = _free_mb(config.output_trace)
            if config.min_free_mb > 0 and free_now < config.min_free_mb:
                receipt["status"] = "incomplete"
                receipt["collector_status"] = "failed"
                receipt["reason"] = f"insufficient disk space at trigger: {free_now} MiB < {config.min_free_mb} MiB"
                _safe_set_external_state(client, "error")
            else:
                dur_ms = int(fired_event.get("duration_ms") or config.duration_ms)
                cmd = build_record_command(config, target_pid, duration_ms=dur_ms)
                proc = subprocess.Popen(
                    cmd,
                    stdout=subprocess.DEVNULL,
                    stderr=stderr_fp,
                    start_new_session=True,
                )
                if on_recorder_pgid is not None:
                    on_recorder_pgid(proc.pid)
                _safe_set_external_state(client, "recording")
                try:
                    rc = proc.wait(timeout=(dur_ms / 1000.0) + config.save_timeout_sec)
                    receipt["recorder_returncode"] = rc
                    if on_recorder_pgid is not None and proc.poll() is not None:
                        on_recorder_pgid(None)
                except subprocess.TimeoutExpired:
                    _terminate_group(proc, signal.SIGTERM)
                    try:
                        proc.wait(timeout=3.0)
                    except subprocess.TimeoutExpired:
                        _terminate_group(proc, signal.SIGKILL)
                        proc.wait(timeout=3.0)
                    if on_recorder_pgid is not None and proc.poll() is not None:
                        on_recorder_pgid(None)
                    receipt["recorder_returncode"] = proc.returncode
                    receipt["status"] = "incomplete"
                    receipt["collector_status"] = "incomplete"
                    receipt["reason"] = "interrupted-trim"
                    _safe_set_external_state(client, "error")
                else:
                    if rc == 0 and config.output_trace.exists():
                        trace_digest, trace_digest_kind = _artifact_digest(config.output_trace)
                        receipt["output_trace_sha256"] = trace_digest
                        receipt["output_trace_digest_kind"] = trace_digest_kind
                        toc_ok, toc_path = _export_toc(config, stderr_path)
                        if toc_ok and toc_path is not None:
                            receipt["toc_path"] = str(toc_path)
                            receipt["toc_sha256"] = _sha256_path(toc_path)
                        receipt["status"] = "complete"
                        receipt["collector_status"] = "complete"
                        _safe_set_external_state(client, "saved")
                    else:
                        receipt["status"] = "incomplete"
                        receipt["collector_status"] = "failed"
                        receipt["reason"] = f"xctrace exited with rc={rc}"
                        _safe_set_external_state(client, "error")
                finally:
                    if on_recorder_pgid is not None and proc.poll() is not None:
                        on_recorder_pgid(None)
        else:
            # window-pretrigger: hold post_trigger_ms tail, then SIGINT for graceful trim/save.
            post_ms = int(fired_event.get("post_trigger_ms")
                          if fired_event.get("post_trigger_ms") is not None
                          else config.post_trigger_ms)
            if post_ms < 0 or post_ms >= config.window_sec * 1000:
                post_ms = config.post_trigger_ms
            tail_end = time.monotonic() + (post_ms / 1000.0)
            while time.monotonic() < tail_end:
                if proc is not None and proc.poll() is not None:
                    break
                if stop_event is not None and stop_event.is_set():
                    break
                time.sleep(0.02)
            _safe_set_external_state(client, "saving")
            assert proc is not None
            if proc.poll() is None:
                receipt["recorder_signal"] = int(signal.SIGINT)
                _terminate_group(proc, signal.SIGINT)
            try:
                rc = proc.wait(timeout=config.save_timeout_sec)
                receipt["recorder_returncode"] = rc
                if on_recorder_pgid is not None and proc.poll() is not None:
                    on_recorder_pgid(None)
            except subprocess.TimeoutExpired:
                _terminate_group(proc, signal.SIGTERM)
                try:
                    proc.wait(timeout=3.0)
                except subprocess.TimeoutExpired:
                    _terminate_group(proc, signal.SIGKILL)
                    proc.wait(timeout=3.0)
                if on_recorder_pgid is not None and proc.poll() is not None:
                    on_recorder_pgid(None)
                receipt["recorder_returncode"] = proc.returncode
                receipt["status"] = "incomplete"
                receipt["collector_status"] = "incomplete"
                receipt["reason"] = "interrupted-trim"
                _safe_set_external_state(client, "error")
            else:
                if rc == 0 and config.output_trace.exists():
                    trace_digest, trace_digest_kind = _artifact_digest(config.output_trace)
                    receipt["output_trace_sha256"] = trace_digest
                    receipt["output_trace_digest_kind"] = trace_digest_kind
                    toc_ok, toc_path = _export_toc(config, stderr_path)
                    if toc_ok and toc_path is not None:
                        receipt["toc_path"] = str(toc_path)
                        receipt["toc_sha256"] = _sha256_path(toc_path)
                    receipt["status"] = "complete"
                    receipt["collector_status"] = "complete"
                    _safe_set_external_state(client, "saved")
                else:
                    receipt["status"] = "incomplete"
                    receipt["collector_status"] = "incomplete"
                    receipt["reason"] = f"interrupted-trim (rc={rc})"
                    _safe_set_external_state(client, "error")
            finally:
                if on_recorder_pgid is not None and proc.poll() is not None:
                    on_recorder_pgid(None)
    except BaseException as exc:
        receipt["status"] = "failed"
        receipt["collector_status"] = "failed"
        receipt["reason"] = str(exc) if str(exc) else type(exc).__name__
        _safe_set_external_state(client, "error")
        if proc is not None and proc.poll() is None:
            _terminate_and_reap(proc)
        if not isinstance(exc, Exception):
            raise
    finally:
        if notify_waiter is not None:
            notify_waiter.close()
        if proc is not None and proc.poll() is None:
            _terminate_and_reap(proc)
        if on_recorder_pgid is not None:
            on_recorder_pgid(None)
        if stderr_fp is not None:
            stderr_fp.close()
        if client is not None:
            client.close()
        receipt["completed_at"] = _utc_now()
        _atomic_write_json(config.receipt_path, receipt)

    return receipt


def _parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="External xctrace sidecar for dxmt9 triggers")
    parser.add_argument("--socket", required=True, type=Path, help="Engine AF_UNIX control socket")
    parser.add_argument("--output", required=True, type=Path, help="Output .trace path")
    parser.add_argument("--receipt", type=Path, help="Sidecar receipt JSON path")
    parser.add_argument("--mode", choices=("attach-on-trigger", "window-pretrigger"), default="attach-on-trigger")
    parser.add_argument("--template", default="Time Profiler", help="Instruments template name")
    parser.add_argument("--window-sec", type=int, default=10, help="Pre-trigger window seconds")
    parser.add_argument("--post-trigger-ms", type=int, default=1000, help="Tail wait before SIGINT")
    parser.add_argument("--duration-ms", type=int, default=5000, help="attach-on-trigger duration ms")
    parser.add_argument("--save-timeout-sec", type=float, default=30.0)
    parser.add_argument("--connect-timeout-sec", type=float, default=20.0)
    parser.add_argument("--min-free-mb", type=int, default=DEFAULT_MIN_FREE_MB)
    parser.add_argument("--xctrace-bin", action="append", default=None, help="Override xctrace command token")
    parser.add_argument("--no-export-toc", action="store_true")
    parser.add_argument("--skip-template-check", action="store_true")
    parser.add_argument("--require-fire", action="store_true")
    parser.add_argument("--run-id", default="")
    parser.add_argument("--attempt-id", default="")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = _parse_args(argv)
    receipt_path = args.receipt or Path(str(args.output) + ".sidecar-receipt.json")
    xctrace_cmd = tuple(args.xctrace_bin) if args.xctrace_bin else ("xcrun", "xctrace")
    cfg = SidecarConfig(
        socket_path=args.socket,
        output_trace=args.output,
        receipt_path=receipt_path,
        mode=args.mode,
        template=args.template,
        window_sec=args.window_sec,
        post_trigger_ms=args.post_trigger_ms,
        duration_ms=args.duration_ms,
        save_timeout_sec=args.save_timeout_sec,
        connect_timeout_sec=args.connect_timeout_sec,
        min_free_mb=args.min_free_mb,
        xctrace_cmd=xctrace_cmd,
        export_toc=not args.no_export_toc,
        check_templates=not args.skip_template_check,
        run_id=args.run_id,
        attempt_id=args.attempt_id,
        require_fire=args.require_fire,
    )
    receipt = run_sidecar(cfg)
    print(json.dumps(receipt, indent=2, sort_keys=True))
    return 0 if receipt["status"] in ("complete", "not_fired") else 1


if __name__ == "__main__":
    raise SystemExit(main())
