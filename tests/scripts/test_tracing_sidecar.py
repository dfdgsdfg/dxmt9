#!/usr/bin/env python3
"""Deterministic tests for control_client, tracing_sidecar, trace_ctl, and run_experiment flags."""
from __future__ import annotations

import json
import os
import signal
import socket
import stat
import subprocess
import sys
import tempfile
import textwrap
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from scripts.tracing.control_client import ControlClient, discover_sessions  # noqa: E402
from scripts.tracing.tracing_sidecar import (  # noqa: E402
    SidecarConfig,
    preflight_xctrace,
    run_sidecar,
)


def _write_fake_xctrace(script_path: Path, *, hang_on_sigint: bool = False, missing_template: bool = False) -> Path:
    body = textwrap.dedent(
        f"""\
        #!/usr/bin/env python3
        import os, signal, sys, time
        from pathlib import Path

        args = sys.argv[1:]
        if not args:
            sys.exit(2)
        if args[0] == "version":
            print("xctrace version 16.3 (fake)")
            sys.exit(0)
        if args[0] == "list" and len(args) > 1 and args[1] == "templates":
            if {missing_template!r}:
                print("Allocations")
            else:
                print("Time Profiler\\nSystem Trace\\nMetal System Trace")
            sys.exit(0)
        if args[0] == "export":
            print('<?xml version="1.0"?><trace-toc><run number="1"><data><table schema="time-profile"/></data></run></trace-toc>')
            sys.exit(0)
        if args[0] == "record":
            out_idx = args.index("--output") + 1
            out_path = Path(args[out_idx])
            is_window = "--window" in args
            got_sigint = {{"flag": False}}
            def on_sigint(signum, frame):
                got_sigint["flag"] = True
                if not {hang_on_sigint!r}:
                    out_path.mkdir(parents=True, exist_ok=True)
                    (out_path / "form.template").write_text("fake-window-sigint")
                    sys.exit(0)
            signal.signal(signal.SIGINT, on_sigint)
            if is_window:
                while True:
                    time.sleep(0.05)
            else:
                time.sleep(0.1)
                out_path.mkdir(parents=True, exist_ok=True)
                (out_path / "form.template").write_text("fake-attach")
                sys.exit(0)
        sys.exit(2)
        """
    )
    script_path.write_text(body, encoding="utf-8")
    script_path.chmod(0o755)
    return script_path


class _MockControlServer:
    def __init__(self, sock_path: Path) -> None:
        self.sock_path = sock_path
        self.sock_path.parent.mkdir(parents=True, exist_ok=True)
        self.sock_path.parent.chmod(0o700)
        self._srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self._srv.bind(str(sock_path))
        self.sock_path.chmod(0o600)
        self._srv.listen(4)
        self._srv.settimeout(0.2)
        self._stop = threading.Event()
        self._clients: list[socket.socket] = []
        self.external_states: list[str] = []
        self._lock = threading.Lock()
        self._thread = threading.Thread(target=self._serve, daemon=True)
        self._thread.start()

    def _serve(self) -> None:
        while not self._stop.is_set():
            try:
                conn, _ = self._srv.accept()
            except OSError:
                continue
            conn.settimeout(0.2)
            with self._lock:
                self._clients.append(conn)
            threading.Thread(target=self._handle, args=(conn,), daemon=True).start()

    def _handle(self, conn: socket.socket) -> None:
        buf = b""
        while not self._stop.is_set():
            try:
                data = conn.recv(4096)
            except socket.timeout:
                continue
            except OSError:
                break
            if not data:
                break
            buf += data
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                if not line:
                    continue
                msg = json.loads(line.decode("utf-8"))
                req_type = msg.get("type")
                req_id = msg.get("id")
                if req_type == "hello":
                    resp = {"schema": "dxmt9.trace.control.v1", "type": "response", "id": req_id, "ok": True,
                            "pid": os.getpid(), "process_start_id": "12345", "exe_basename": "mock.exe",
                            "version": "test", "perfetto_compiled": True}
                elif req_type == "status":
                    resp = {"schema": "dxmt9.trace.control.v1", "type": "response", "id": req_id, "ok": True,
                            "triggers_active": True, "external_state": self.external_states[-1] if self.external_states else "idle"}
                elif req_type == "set_external_state":
                    self.external_states.append(str(msg.get("state")))
                    resp = {"schema": "dxmt9.trace.control.v1", "type": "response", "id": req_id, "ok": True,
                            "external_state": self.external_states[-1]}
                else:
                    resp = {"schema": "dxmt9.trace.control.v1", "type": "response", "id": req_id, "ok": True}
                try:
                    conn.sendall((json.dumps(resp) + "\n").encode("utf-8"))
                except OSError:
                    return

    def emit_event(self, payload: dict[str, object]) -> None:
        raw = (json.dumps(payload) + "\n").encode("utf-8")
        with self._lock:
            for c in list(self._clients):
                try:
                    c.sendall(raw)
                except OSError:
                    pass

    def close(self) -> None:
        self._stop.set()
        self._srv.close()
        with self._lock:
            for c in self._clients:
                c.close()
        self._thread.join(timeout=2.0)
        if self.sock_path.exists():
            self.sock_path.unlink()


class TracingSidecarTests(unittest.TestCase):
    def test_preflight_failures(self) -> None:
        with tempfile.TemporaryDirectory(prefix="dxmt9-sc-") as tmp:
            tdir = Path(tmp)
            fake = _write_fake_xctrace(tdir / "fake_xctrace.py", missing_template=True)
            res = preflight_xctrace(
                xctrace_cmd=(sys.executable, str(fake)),
                template="Time Profiler",
                output_path=tdir / "out.trace",
                min_free_mb=0,
            )
            self.assertFalse(res["ok"])
            self.assertTrue(any("template not found" in e for e in res["errors"]))

            res_disk = preflight_xctrace(
                xctrace_cmd=(sys.executable, str(fake)),
                template="Allocations",
                output_path=tdir / "out2.trace",
                min_free_mb=999_999_999,
            )
            self.assertFalse(res_disk["ok"])
            self.assertTrue(any("insufficient disk space" in e for e in res_disk["errors"]))

    def test_attach_on_trigger_complete(self) -> None:
        with tempfile.TemporaryDirectory(prefix="dxmt9-sc-") as tmp:
            tdir = Path(tmp)
            fake = _write_fake_xctrace(tdir / "fake_xctrace.py")
            sock_path = tdir / "ctl.sock"
            srv = _MockControlServer(sock_path)
            try:
                holder: dict[str, object] = {}
                cfg = SidecarConfig(
                    socket_path=sock_path,
                    output_trace=tdir / "attach.trace",
                    receipt_path=tdir / "attach.receipt.json",
                    mode="attach-on-trigger",
                    template="Time Profiler",
                    duration_ms=200,
                    min_free_mb=0,
                    xctrace_cmd=(sys.executable, str(fake)),
                )
                t = threading.Thread(target=lambda: holder.setdefault("r", run_sidecar(cfg)))
                t.start()
                time.sleep(0.25)
                srv.emit_event({
                    "schema": "dxmt9.trace.control.v1",
                    "type": "trigger_fired",
                    "fire": {"fire_seq": "1", "rule_id": 1, "kind": "gpu_time_ms", "duration_ms": 200},
                })
                t.join(timeout=10.0)
                receipt = holder["r"]
                self.assertEqual(receipt["status"], "complete")
                self.assertEqual(receipt["trigger_outcome"], "fired")
                self.assertEqual(receipt["collector_status"], "complete")
                self.assertFalse(receipt["pretrigger_recorder_active"])
                self.assertTrue(bool(receipt["output_trace_sha256"]))
                self.assertTrue(bool(receipt["toc_sha256"]))
                self.assertIn("recording", srv.external_states)
                self.assertIn("saved", srv.external_states)
            finally:
                srv.close()

    def test_window_pretrigger_sigint_save_and_timeout_incomplete(self) -> None:
        with tempfile.TemporaryDirectory(prefix="dxmt9-sc-") as tmp:
            tdir = Path(tmp)
            fake_ok = _write_fake_xctrace(tdir / "fake_ok.py", hang_on_sigint=False)
            sock_path = tdir / "ctl1.sock"
            srv = _MockControlServer(sock_path)
            try:
                holder: dict[str, object] = {}
                cfg = SidecarConfig(
                    socket_path=sock_path,
                    output_trace=tdir / "win.trace",
                    receipt_path=tdir / "win.receipt.json",
                    mode="window-pretrigger",
                    template="Time Profiler",
                    window_sec=5,
                    post_trigger_ms=100,
                    save_timeout_sec=5.0,
                    startup_grace_sec=0.2,
                    min_free_mb=0,
                    xctrace_cmd=(sys.executable, str(fake_ok)),
                )
                t = threading.Thread(target=lambda: holder.setdefault("r", run_sidecar(cfg)))
                t.start()
                for _ in range(40):
                    if "armed_window" in srv.external_states:
                        break
                    time.sleep(0.05)
                self.assertIn("armed_window", srv.external_states)
                srv.emit_event({
                    "schema": "dxmt9.trace.control.v1",
                    "type": "trigger_fired",
                    "fire": {"fire_seq": "1", "rule_id": 2, "kind": "present_hitch", "post_trigger_ms": 100},
                })
                t.join(timeout=10.0)
                receipt = holder["r"]
                self.assertEqual(receipt["status"], "complete")
                self.assertEqual(receipt["recorder_signal"], int(signal.SIGINT))
                self.assertTrue(receipt["pretrigger_recorder_active"])
                self.assertIn("saving", srv.external_states)
                self.assertIn("saved", srv.external_states)
            finally:
                srv.close()

            # Timeout on SIGINT trim must fail closed as incomplete / interrupted-trim.
            fake_hang = _write_fake_xctrace(tdir / "fake_hang.py", hang_on_sigint=True)
            sock_path2 = tdir / "ctl2.sock"
            srv2 = _MockControlServer(sock_path2)
            try:
                holder2: dict[str, object] = {}
                cfg2 = SidecarConfig(
                    socket_path=sock_path2,
                    output_trace=tdir / "hang.trace",
                    receipt_path=tdir / "hang.receipt.json",
                    mode="window-pretrigger",
                    template="Time Profiler",
                    window_sec=5,
                    post_trigger_ms=50,
                    save_timeout_sec=0.4,
                    startup_grace_sec=0.15,
                    min_free_mb=0,
                    xctrace_cmd=(sys.executable, str(fake_hang)),
                )
                t2 = threading.Thread(target=lambda: holder2.setdefault("r", run_sidecar(cfg2)))
                t2.start()
                for _ in range(40):
                    if "armed_window" in srv2.external_states:
                        break
                    time.sleep(0.05)
                srv2.emit_event({
                    "schema": "dxmt9.trace.control.v1",
                    "type": "trigger_fired",
                    "fire": {"fire_seq": "1", "rule_id": 2, "kind": "gpu_time_ms", "post_trigger_ms": 50},
                })
                t2.join(timeout=10.0)
                r2 = holder2["r"]
                self.assertEqual(r2["status"], "incomplete")
                self.assertEqual(r2["reason"], "interrupted-trim")
                self.assertTrue(r2["pretrigger_recorder_active"])
            finally:
                srv2.close()

    def test_not_fired_and_discover_and_cli(self) -> None:
        with tempfile.TemporaryDirectory(prefix="dxmt9-sc-") as tmp:
            tdir = Path(tmp)
            fake = _write_fake_xctrace(tdir / "fake.py")
            sock_path = tdir / "p1.sock"
            srv = _MockControlServer(sock_path)
            try:
                sessions = discover_sessions(tdir)
                self.assertEqual(len(sessions), 1)
                self.assertEqual(sessions[0]["exe_basename"], "mock.exe")

                cli = subprocess.run(
                    [sys.executable, str(ROOT / "scripts/tracing/trace_ctl.py"),
                     "--runtime-dir", str(tdir), "status"],
                    check=True, text=True, capture_output=True,
                )
                self.assertIn('"triggers_active": true', cli.stdout)

                holder: dict[str, object] = {}
                cfg = SidecarConfig(
                    socket_path=sock_path,
                    output_trace=tdir / "nf.trace",
                    receipt_path=tdir / "nf.receipt.json",
                    mode="attach-on-trigger",
                    min_free_mb=0,
                    require_fire=True,
                    xctrace_cmd=(sys.executable, str(fake)),
                )
                t = threading.Thread(target=lambda: holder.setdefault("r", run_sidecar(cfg)))
                t.start()
                time.sleep(0.2)
                srv.emit_event({"schema": "dxmt9.trace.control.v1", "type": "process_exiting"})
                t.join(timeout=5.0)
                self.assertEqual(holder["r"]["trigger_outcome"], "not_fired")
                self.assertEqual(holder["r"]["status"], "failed")
            finally:
                srv.close()

    def test_run_experiment_dry_run_trigger_and_sidecar_validation(self) -> None:
        ok = subprocess.run(
            [
                sys.executable,
                str(ROOT / "scripts/run_apps/run_experiment.py"),
                "run",
                "conf-d3d9-triangle",
                "--timeout",
                "60",
                "--trace",
                "--trace-dry-run",
                "--trace-trigger",
                "gpu_ms>16.7:frames=3:duration=5000",
                "--trace-sidecar",
                "window-pretrigger",
                "--trace-sidecar-window",
                "10",
                "--trace-sidecar-post-ms",
                "1000",
                "--trace-sidecar-min-free-mb",
                "0",
            ],
            text=True,
            capture_output=True,
            timeout=30,
        )
        self.assertEqual(ok.returncode, 0, msg=ok.stderr or ok.stdout)
        data = json.loads(ok.stdout)
        self.assertEqual(data["trigger_spec"], "gpu_ms>16.7:frames=3:duration=5000")
        self.assertTrue(data["sidecar"]["pretrigger_recorder_active"])
        self.assertIn("DXMT9_TRACE_CONTROL_SOCKET", data["observer_config"]["environment"])

        bad = subprocess.run(
            [
                sys.executable,
                str(ROOT / "scripts/run_apps/run_experiment.py"),
                "run",
                "conf-d3d9-triangle",
                "--timeout",
                "60",
                "--trace",
                "--trace-dry-run",
                "--trace-sidecar",
                "window-pretrigger",
                "--trace-sidecar-window",
                "10",
                "--trace-sidecar-post-ms",
                "10000",
                "--trace-sidecar-min-free-mb",
                "0",
            ],
            text=True,
            capture_output=True,
            timeout=30,
        )
        self.assertEqual(bad.returncode, 2)
        bad_data = json.loads(bad.stdout)
        self.assertIsNotNone(bad_data["preflight_error"])


if __name__ == "__main__":
    unittest.main()
