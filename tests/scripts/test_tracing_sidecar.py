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

from scripts.tracing import tracing_store  # noqa: E402
from scripts.tracing.control_client import ControlClient, ControlError, discover_sessions  # noqa: E402
from scripts.tracing.tracing_sidecar import (  # noqa: E402
    SidecarConfig,
    preflight_xctrace,
    run_sidecar,
)
from scripts.run_apps.tracing_harness import (  # noqa: E402
    TRACE_PROFILES,
    attempt_paths,
    make_trace_request,
    verify_engine_receipt,
)


def _write_fake_xctrace(script_path: Path, *, hang_on_sigint: bool = False, missing_template: bool = False) -> Path:
    body = textwrap.dedent(
        f"""\
        #!/usr/bin/env python3
        import ctypes, os, signal, sys, time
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
            if "--notify-tracing-started" in args and sys.platform == "darwin":
                n_idx = args.index("--notify-tracing-started") + 1
                notify_name = args[n_idx].encode("utf-8")
                try:
                    lib = ctypes.CDLL("/usr/lib/libSystem.B.dylib")
                    lib.notify_post.argtypes = [ctypes.c_char_p]
                    lib.notify_post.restype = ctypes.c_int
                    lib.notify_post(notify_name)
                except OSError:
                    pass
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

    def test_tree_sha256_seals_into_observations_sqlite(self) -> None:
        with tempfile.TemporaryDirectory(prefix="dxmt9-sc-tree-") as tmp:
            tdir = Path(tmp)
            fake = _write_fake_xctrace(tdir / "fake_xctrace.py")
            sock_path = tdir / "ctl.sock"
            srv = _MockControlServer(sock_path)
            try:
                holder: dict[str, object] = {}
                trace_dir = tdir / "attach.trace"
                cfg = SidecarConfig(
                    socket_path=sock_path,
                    output_trace=trace_dir,
                    receipt_path=tdir / "attach.receipt.json",
                    mode="attach-on-trigger",
                    template="Time Profiler",
                    duration_ms=200,
                    min_free_mb=0,
                    xctrace_cmd=(sys.executable, str(fake)),
                )
                t = threading.Thread(target=lambda: holder.setdefault("r", run_sidecar(cfg)))
                t.start()
                time.sleep(0.2)
                srv.emit_event({
                    "schema": "dxmt9.trace.control.v1",
                    "type": "trigger_fired",
                    "fire": {"fire_seq": "1", "rule_id": 1, "kind": "gpu_time_ms", "duration_ms": 200},
                })
                t.join(timeout=10.0)
                receipt = holder["r"]
                expected_sha, _size, expected_kind = tracing_store.artifact_identity(trace_dir)
                self.assertEqual(receipt["output_trace_digest_kind"], "tree-sha256-v1")
                self.assertEqual(expected_kind, "tree-sha256-v1")
                self.assertEqual(receipt["output_trace_sha256"], expected_sha)
                db_path = tdir / "observations.sqlite"
                tracing_store.publish_store(
                    db_path,
                    run_id="r1",
                    attempt_id="a1",
                    provenance={"run_id": "r1"},
                    bundles=[],
                    artifacts=[{
                        "role": "xctrace-sidecar",
                        "path": str(trace_dir),
                        "sha256": receipt["output_trace_sha256"],
                        "digest_kind": receipt["output_trace_digest_kind"],
                    }],
                )
                self.assertTrue(db_path.is_file())
            finally:
                srv.close()

    def test_control_client_eof_and_overall_deadline(self) -> None:
        with tempfile.TemporaryDirectory(prefix="dxmt9-cc-") as tmp:
            tdir = Path(tmp)
            sock_path = tdir / "eof.sock"
            srv = _MockControlServer(sock_path)
            try:
                client = ControlClient(sock_path, timeout=0.5)
                client.connect()
                srv.close()
                self.assertIsNone(client.next_event(timeout=0.5))
                self.assertTrue(client.is_closed)
            finally:
                if sock_path.exists():
                    srv.close()

            # Server that continuously pushes unrelated events without replying.
            spam_sock = tdir / "spam.sock"
            lsock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            lsock.bind(str(spam_sock))
            lsock.listen(1)
            stop_spam = threading.Event()

            def spam() -> None:
                conn, _ = lsock.accept()
                with conn:
                    while not stop_spam.is_set():
                        try:
                            conn.sendall(b'{"schema":"dxmt9.trace.control.v1","type":"external_state_changed"}\n')
                        except OSError:
                            break
                        time.sleep(0.03)

            st = threading.Thread(target=spam, daemon=True)
            st.start()
            try:
                with ControlClient(spam_sock, timeout=0.5) as cc:
                    start = time.monotonic()
                    with self.assertRaises(ControlError):
                        cc.request("status", timeout=0.18)
                    elapsed = time.monotonic() - start
                    self.assertLess(elapsed, 0.8)
            finally:
                stop_spam.set()
                lsock.close()
                st.join(timeout=2.0)

    def test_stop_event_aborts_connect_retry_and_verify_receipt_not_fired(self) -> None:
        with tempfile.TemporaryDirectory(prefix="dxmt9-nf-") as tmp:
            tdir = Path(tmp)
            fake = _write_fake_xctrace(tdir / "fake.py")
            stop = threading.Event()
            stop.set()
            start = time.monotonic()
            res = run_sidecar(
                SidecarConfig(
                    socket_path=tdir / "missing.sock",
                    output_trace=tdir / "out.trace",
                    receipt_path=tdir / "out.receipt.json",
                    connect_timeout_sec=10.0,
                    min_free_mb=0,
                    xctrace_cmd=(sys.executable, str(fake)),
                ),
                stop_event=stop,
            )
            self.assertLess(time.monotonic() - start, 2.0)
            self.assertEqual(res["status"], "not_fired")
            self.assertEqual(res["trigger_outcome"], "not_fired")

            paths = attempt_paths(tdir, "rnf")
            paths["root"].mkdir(parents=True, exist_ok=True)
            req = make_trace_request(
                TRACE_PROFILES["timeline"],
                run_id="rnf",
                attempt_id="a1",
                paths=paths,
                trigger_spec="frame>=999999",
            )
            receipt = {
                "schema": "dxmt9.trace.receipt.v1",
                "run_id": req["run_id"],
                "attempt_id": req["attempt_id"],
                "profile_id": req["profile_id"],
                "config_sha256": req["config_sha256"],
                "status": "not_fired",
                "trigger_fired": False,
            }
            paths["receipt"].write_text(json.dumps(receipt), encoding="utf-8")
            ok_nf = verify_engine_receipt(paths["receipt"], req, paths["pftrace"], require_fire=False)
            self.assertTrue(ok_nf["qualified"])
            self.assertEqual(ok_nf["status"], "not_fired")
            fail_req = verify_engine_receipt(paths["receipt"], req, paths["pftrace"], require_fire=True)
            self.assertFalse(fail_req["qualified"])
            self.assertIn("trigger_not_fired", fail_req["errors"])

            bad_receipt = dict(receipt, config_sha256="0" * 64)
            paths["receipt"].write_text(json.dumps(bad_receipt), encoding="utf-8")
            fail_digest = verify_engine_receipt(paths["receipt"], req, paths["pftrace"], require_fire=False)
            self.assertFalse(fail_digest["qualified"])

    def test_pgid_cleared_before_toc_export_and_control_client_oserror(self) -> None:
        from unittest import mock

        with tempfile.TemporaryDirectory(prefix="dxmt9-pgid-") as tmp:
            tdir = Path(tmp)
            fake = _write_fake_xctrace(tdir / "fake_xctrace.py")
            sock_path = tdir / "ctl.sock"
            srv = _MockControlServer(sock_path)
            pgid_log: list[int | None] = []
            pgid_at_toc: list[int | None] = []

            def spy_export_toc(config: SidecarConfig, stderr_path: Path) -> tuple[bool, Path | None]:
                pgid_at_toc.append(pgid_log[-1] if pgid_log else -1)
                return False, None

            try:
                holder: dict[str, object] = {}
                cfg = SidecarConfig(
                    socket_path=sock_path,
                    output_trace=tdir / "attach.trace",
                    receipt_path=tdir / "attach.receipt.json",
                    mode="attach-on-trigger",
                    template="Time Profiler",
                    duration_ms=100,
                    min_free_mb=0,
                    xctrace_cmd=(sys.executable, str(fake)),
                )
                with mock.patch("scripts.tracing.tracing_sidecar._export_toc", side_effect=spy_export_toc):
                    t = threading.Thread(
                        target=lambda: holder.setdefault(
                            "r", run_sidecar(cfg, on_recorder_pgid=pgid_log.append)
                        )
                    )
                    t.start()
                    time.sleep(0.25)
                    srv.emit_event({
                        "schema": "dxmt9.trace.control.v1",
                        "type": "trigger_fired",
                        "fire": {"fire_seq": "1", "rule_id": 1, "kind": "gpu_time_ms", "duration_ms": 100},
                    })
                    t.join(timeout=10.0)
                self.assertEqual(pgid_at_toc, [None])
            finally:
                srv.close()

            # ControlClient maps ConnectionResetError from recv() to ControlError.
            class _ResetSock:
                def recv(self, _n: int) -> bytes:
                    raise ConnectionResetError("boom")

                def close(self) -> None:
                    pass

            fake_sock = _ResetSock()
            client = ControlClient(tdir / "unused.sock")
            client._sock = fake_sock  # type: ignore[assignment]
            with mock.patch("scripts.tracing.control_client.select.select", return_value=([fake_sock], [], [])):
                with self.assertRaises(ControlError):
                    client._read_message(1.0)
            self.assertTrue(client.is_closed)


if __name__ == "__main__":
    unittest.main()
