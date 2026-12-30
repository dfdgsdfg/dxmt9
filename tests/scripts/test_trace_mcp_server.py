#!/usr/bin/env python3
"""Deterministic tests for the built-in stdio dxmt9 trace analysis MCP server."""
from __future__ import annotations

import json
import sqlite3
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from scripts.tracing.trace_mcp_server import Dxmt9TraceMcpServer, TOOL_DEFINITIONS  # noqa: E402


class TraceMcpServerTests(unittest.TestCase):
    def _make_fixture_root(self, tmp: Path) -> tuple[Path, Path, Path, Path, Path]:
        out_root = tmp / "out"
        attempt = out_root / "app-trace-run1" / "tracing" / "run1"
        attempt.mkdir(parents=True)
        manifest = {
            "run_id": "run1",
            "attempt_id": "att1",
            "qualification": {"status": "complete", "required_trace_qualified": True},
            "sidecar": {"pretrigger_recorder_active": True},
        }
        (attempt / "trace-manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
        receipt = {"schema": "dxmt9.trace.receipt.v1", "status": "complete", "loss": {"total": "0"}}
        (attempt / "trace-receipt.json").write_text(json.dumps(receipt), encoding="utf-8")
        db_path = attempt / "observations.sqlite"
        conn = sqlite3.connect(db_path)
        conn.execute("CREATE TABLE slice(id INTEGER PRIMARY KEY, name TEXT, dur INTEGER)")
        conn.execute("INSERT INTO slice(name, dur) VALUES ('Encode', 42)")
        conn.commit()
        conn.close()
        pftrace = attempt / "engine.pftrace"
        pftrace.write_bytes(b"fake-pftrace")
        trace_bundle = attempt / "sidecar.trace"
        trace_bundle.mkdir()
        toc = Path(str(trace_bundle) + ".toc.xml")
        toc.write_text(
            '<?xml version="1.0"?><trace-toc><run number="1"><data><table schema="time-profile"/></data></run></trace-toc>',
            encoding="utf-8",
        )
        sc_receipt = attempt / "sidecar-receipt.json"
        sc_receipt.write_text(json.dumps({"status": "complete", "pretrigger_recorder_active": True}), encoding="utf-8")
        flight = out_root / "app.flight"
        flight.write_text("dxmt9-flight\nCommitSubmit seq=1\nPresentHitch cause=2\n", encoding="utf-8")
        return out_root, db_path, pftrace, trace_bundle, flight

    def test_initialize_tools_resources_and_readonly_analysis(self) -> None:
        with tempfile.TemporaryDirectory(prefix="dxmt9-mcp-") as tmp:
            tdir = Path(tmp)
            out_root, db_path, pftrace, trace_bundle, flight = self._make_fixture_root(tdir)
            outside = tdir / "secret.sqlite"
            sqlite3.connect(outside).close()
            symlink_escape = out_root / "escape.sqlite"
            symlink_escape.symlink_to(outside)

            srv = Dxmt9TraceMcpServer(
                repo_root=ROOT,
                allowed_roots=(out_root,),
                runtime_dir=tdir / "no-socks",
                processor_resolver=lambda: (Path("/pinned/tp"), {"version": "v58.2"}),
                processor_runner=lambda binary, trace, q: "name,dur\nEncode,42\n",
                runner_exec=lambda cmd, timeout: subprocess.CompletedProcess(
                    cmd, 0, stdout=json.dumps({"will_launch": False, "cmd": cmd}), stderr=""
                ),
            )

            init = srv.handle_message({"jsonrpc": "2.0", "id": 1, "method": "initialize"})
            assert init is not None
            self.assertEqual(init["result"]["serverInfo"]["name"], "dxmt9-trace-mcp")

            tools = srv.handle_message({"jsonrpc": "2.0", "id": 2, "method": "tools/list"})
            assert tools is not None
            self.assertEqual(len(tools["result"]["tools"]), len(TOOL_DEFINITIONS))
            self.assertEqual(len(TOOL_DEFINITIONS), 13)

            listed = srv.call_tool("trace_list_artifacts", {})
            self.assertEqual(listed["data"][0]["run_id"], "run1")
            self.assertTrue(listed["data"][0]["pretrigger_recorder_active"])

            # Read-only SQLite query + provenance envelope.
            obs = srv.call_tool("trace_query_observations", {
                "db_path": str(db_path),
                "sql": "SELECT name, dur FROM slice",
            })
            self.assertEqual(obs["qualification"], "qualified")
            self.assertEqual(obs["loss"], {"total": "0"})
            self.assertTrue(obs["pretrigger_recorder_active"])
            self.assertEqual(obs["data"]["rows"], [["Encode", 42]])
            self.assertIn("observations.sqlite", obs["artifact_digests"])

            # Write SQL rejected.
            with self.assertRaises(ValueError):
                srv.call_tool("trace_query_observations", {
                    "db_path": str(db_path),
                    "sql": "DELETE FROM slice",
                })

            # Path traversal and symlink escape rejected.
            with self.assertRaises(ValueError):
                srv.call_tool("trace_query_observations", {
                    "db_path": str(outside),
                    "sql": "SELECT 1",
                })
            with self.assertRaises(ValueError):
                srv.call_tool("trace_query_observations", {
                    "db_path": str(symlink_escape),
                    "sql": "SELECT 1",
                })

            # Pinned Trace Processor query.
            pf = srv.call_tool("trace_query_pftrace", {
                "pftrace_path": str(pftrace),
                "sql": "SELECT name, dur FROM slice",
            })
            self.assertEqual(pf["data"]["processor_version"], "v58.2")
            self.assertEqual(pf["data"]["rows"], [{"name": "Encode", "dur": "42"}])

            # xctrace TOC inspection.
            xc = srv.call_tool("trace_inspect_xctrace", {"trace_path": str(trace_bundle)})
            self.assertEqual(xc["data"]["runs"][0]["schemas"], ["time-profile"])
            self.assertTrue(xc["pretrigger_recorder_active"])

            # Flight dump read.
            fl = srv.call_tool("trace_read_flight", {"flight_path": str(flight), "max_lines": 2})
            self.assertEqual(fl["data"]["lines"], ["CommitSubmit seq=1", "PresentHitch cause=2"])

            # Dry-run plan tool.
            plan = srv.call_tool("trace_plan_run", {
                "app": "app-d3d9-triangle",
                "trace_sidecar": "window-pretrigger",
                "trace_trigger": ["gpu_ms>16.7:frames=3"],
            })
            self.assertFalse(plan["data"]["will_launch"])
            self.assertIn("--trace-dry-run", plan["data"]["cmd"])
            self.assertTrue(plan["pretrigger_recorder_active"])

            # Resources.
            manifest_txt = srv.read_resource("dxmt9://attempts/run1/manifest")
            self.assertIn('"run_id": "run1"', manifest_txt)
            receipt_txt = srv.read_resource("dxmt9://attempts/run1/receipt")
            self.assertIn('"sidecar"', receipt_txt)

    def test_stdio_ndjson_round_trip(self) -> None:
        proc = subprocess.run(
            [sys.executable, str(ROOT / "scripts/tracing/trace_mcp_server.py")],
            input='{"jsonrpc":"2.0","id":1,"method":"ping"}\n{"jsonrpc":"2.0","id":2,"method":"tools/list"}\n',
            text=True,
            capture_output=True,
            check=True,
            timeout=10,
        )
        lines = [json.loads(ln) for ln in proc.stdout.strip().splitlines()]
        self.assertEqual(lines[0]["id"], 1)
        self.assertEqual(len(lines[1]["result"]["tools"]), 13)

    def test_live_control_tools_and_sessions_resource(self) -> None:
        import os
        import socket
        import threading

        with tempfile.TemporaryDirectory(prefix="dxmt9-mcplive-") as tmp:
            rdir = Path(tmp)
            sock_path = rdir / "p1.sock"
            srv_sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            srv_sock.bind(str(sock_path))
            sock_path.chmod(0o600)
            srv_sock.listen(4)
            srv_sock.settimeout(0.2)
            stop = threading.Event()
            seen_cmds: list[str] = []

            def serve() -> None:
                while not stop.is_set():
                    try:
                        conn, _ = srv_sock.accept()
                    except OSError:
                        continue
                    with conn:
                        buf = b""
                        while not stop.is_set():
                            try:
                                chunk = conn.recv(4096)
                            except OSError:
                                break
                            if not chunk:
                                break
                            buf += chunk
                            while b"\n" in buf:
                                raw, buf = buf.split(b"\n", 1)
                                msg = json.loads(raw.decode("utf-8"))
                                rtype = msg.get("type")
                                seen_cmds.append(str(rtype))
                                resp = {
                                    "schema": "dxmt9.trace.control.v1",
                                    "type": "response",
                                    "id": msg.get("id"),
                                    "ok": True,
                                    "pid": os.getpid(),
                                    "process_start_id": "77",
                                    "exe_basename": "live.exe",
                                    "version": "test",
                                    "perfetto_compiled": True,
                                    "armed_count": 1 if rtype == "arm_triggers" else 0,
                                    "fired": rtype == "fire_now",
                                    "stopped_complete": rtype == "stop_capture",
                                }
                                conn.sendall((json.dumps(resp) + "\n").encode("utf-8"))

            t = threading.Thread(target=serve, daemon=True)
            t.start()
            try:
                mcp = Dxmt9TraceMcpServer(repo_root=ROOT, allowed_roots=(rdir,), runtime_dir=rdir)
                sessions = mcp.call_tool("trace_list_sessions", {})
                self.assertEqual(len(sessions["data"]), 1)
                self.assertEqual(sessions["data"][0]["exe_basename"], "live.exe")
                self.assertIn("live.exe", mcp.read_resource("dxmt9://sessions"))
                self.assertTrue(mcp.call_tool("trace_status", {"socket_path": str(sock_path)})["data"]["ok"])
                self.assertEqual(
                    mcp.call_tool("trace_arm_triggers", {"socket_path": str(sock_path), "rules_text": "frame>=5"})["data"]["armed_count"],
                    1,
                )
                self.assertTrue(
                    mcp.call_tool("trace_fire_now", {"socket_path": str(sock_path), "duration_ms": 500})["data"]["fired"]
                )
                self.assertEqual(
                    mcp.call_tool("trace_disarm_triggers", {"socket_path": str(sock_path)})["data"]["armed_count"],
                    0,
                )
                self.assertTrue(
                    mcp.call_tool("trace_stop_capture", {"socket_path": str(sock_path)})["data"]["stopped_complete"]
                )
                for expected in ("hello", "status", "arm_triggers", "fire_now", "disarm_triggers", "stop_capture"):
                    self.assertIn(expected, seen_cmds)
            finally:
                stop.set()
                srv_sock.close()
                t.join(timeout=2.0)

    def test_security_containment_schema_and_sql_hardening(self) -> None:
        import socket

        with tempfile.TemporaryDirectory(prefix="dxmt9-mcpsec-") as tmp:
            tdir = Path(tmp)
            out_root, db_path, pftrace, trace_bundle, _flight = self._make_fixture_root(tdir)
            rt_dir = tdir / "rt"
            rt_dir.mkdir()
            outside_rt = tdir / "outside-rt"
            outside_rt.mkdir()
            outside_sock = outside_rt / "evil.sock"
            s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            s.bind(str(outside_sock))
            sym_sock = rt_dir / "sym.sock"
            sym_sock.symlink_to(outside_sock)
            outside_toc = tdir / "secret.xml"
            outside_toc.write_text("<trace-toc/>", encoding="utf-8")
            toc_path = Path(str(trace_bundle) + ".toc.xml")
            toc_path.unlink()
            toc_path.symlink_to(outside_toc)
            outside_sc = tdir / "secret-sc.json"
            outside_sc.write_text('{"status":"complete"}', encoding="utf-8")
            sc_path = trace_bundle.parent / "sidecar-receipt.json"
            sc_path.unlink()
            sc_path.symlink_to(outside_sc)

            srv = Dxmt9TraceMcpServer(
                repo_root=ROOT,
                allowed_roots=(out_root,),
                runtime_dir=rt_dir,
                processor_resolver=lambda: (Path("/pinned/tp"), {"version": "v58.2"}),
                processor_runner=lambda binary, trace, q: "name,dur\nEncode,42\n",
                runner_exec=lambda cmd, timeout: subprocess.CompletedProcess(cmd, 0, stdout="{}", stderr=""),
            )
            try:
                # Socket containment & symlink rejection.
                with self.assertRaises(ValueError):
                    srv.call_tool("trace_status", {"socket_path": str(outside_sock)})
                with self.assertRaises(ValueError):
                    srv.call_tool("trace_status", {"socket_path": str(sym_sock)})
                with self.assertRaises(ValueError):
                    srv.call_tool("trace_status", {"socket_path": str(db_path)})

                # Schema & CLI arg-injection checks.
                with self.assertRaises(ValueError):
                    srv.call_tool("trace_list_artifacts", {"extra": 1})
                with self.assertRaises(ValueError):
                    srv.call_tool("trace_list_artifacts", {"limit": True})
                with self.assertRaises(ValueError):
                    srv.call_tool("trace_plan_run", {"app": "--help"})
                with self.assertRaises(ValueError):
                    srv.call_tool("trace_plan_run", {"app": "ok", "trace_profile": "-x"})
                with self.assertRaises(ValueError):
                    srv.call_tool("trace_plan_run", {"app": "ok", "trace_trigger": "frame>=1"})  # type: ignore[arg-type]
                with self.assertRaises(ValueError):
                    srv.call_tool("trace_plan_run", {"app": "ok", "trace_trigger": ["-bad"]})
                with self.assertRaises(ValueError):
                    srv.call_tool("trace_run_triggered", {"app": "ok", "timeout_sec": float("inf")})
                with self.assertRaises(ValueError):
                    srv.call_tool("trace_run_triggered", {"app": "ok", "timeout_sec": 601})
                with self.assertRaises(ValueError):
                    srv.call_tool("trace_run_triggered", {"app": "ok", "timeout_sec": True})  # type: ignore[dict-item]

                # Symlinked toc_path & sidecar-receipt.json rejected.
                with self.assertRaises(ValueError):
                    srv.call_tool("trace_inspect_xctrace", {"trace_path": str(trace_bundle)})

                # SQL hardening (including quoted-identifier bypasses and Perfetto extensions).
                for bad_sql in (
                    "SELECT 1 -- comment",
                    "SELECT /* comment */ 1",
                    "ATTACH DATABASE '/tmp/x' AS x",
                    "PRAGMA table_info(slice)",
                    "SELECT 1) UNION SELECT (2",
                    "SELECT 1; SELECT 2",
                    "SELECT \"'\" ) ; ATTACH DATABASE '/tmp/pwn.db' AS p ; CREATE TABLE p.t AS SELECT 1 ; SELECT * FROM ( SELECT \"'\"",
                    "SELECT \"'\" ) ; INCLUDE PERFETTO MODULE android.startup ; SELECT * FROM ( SELECT \"'\"",
                    "SELECT `'`, 1; DROP TABLE x; SELECT `'`",
                    "SELECT [']; PRAGMA writable_schema=1; SELECT [']",
                    "SELECT 1 AS \"'\"; IMPORT foo",
                    "SELECT RUN_METRIC('x')",
                ):
                    with self.assertRaises(ValueError, msg=bad_sql):
                        srv.call_tool("trace_query_observations", {"db_path": str(db_path), "sql": bad_sql})
                    with self.assertRaises(ValueError, msg=bad_sql):
                        srv.call_tool("trace_query_pftrace", {"pftrace_path": str(pftrace), "sql": bad_sql})
                with self.assertRaises(ValueError):
                    srv.call_tool("trace_query_pftrace", {"pftrace_path": str(pftrace), "sql": "EXPLAIN SELECT 1"})

                # Legitimate quoted identifiers and string literals remain accepted.
                for good_sql in (
                    "SELECT 1 AS \"'\"",
                    "SELECT \"dur\" FROM \"slice\"",
                    "SELECT `dur` FROM `slice`",
                    "SELECT [dur] FROM [slice]",
                ):
                    ok_pf = srv.call_tool("trace_query_pftrace", {"pftrace_path": str(pftrace), "sql": good_sql})
                    self.assertEqual(ok_pf["status"], "ok")

                # Literal containing comment/semicolon tokens still allowed; CTE works under authorizer.
                lit = srv.call_tool("trace_query_observations", {
                    "db_path": str(db_path),
                    "sql": "SELECT 'a;b--c' AS s",
                })
                self.assertEqual(lit["data"]["rows"], [["a;b--c"]])
                cte = srv.call_tool("trace_query_observations", {
                    "db_path": str(db_path),
                    "sql": "WITH c AS (SELECT name FROM slice) SELECT name FROM c",
                })
                self.assertEqual(cte["data"]["rows"], [["Encode"]])

                # Flight extension and byte-size cap checks.
                with self.assertRaises(ValueError):
                    srv.call_tool("trace_read_flight", {"flight_path": str(pftrace)})
                from unittest import mock
                with mock.patch("scripts.tracing.trace_mcp_server.MAX_FLIGHT_BYTES", 4):
                    with self.assertRaises(ValueError):
                        srv.call_tool("trace_read_flight", {"flight_path": str(_flight)})

                # Non-dict params returns JSON-RPC -32602 instead of crashing.
                bad_params = srv.handle_message({"jsonrpc": "2.0", "id": 99, "method": "ping", "params": [1, 2]})
                assert bad_params is not None
                self.assertEqual(bad_params["error"]["code"], -32602)

                # Content-Length framing bounds and multi-header support.
                import io
                from scripts.tracing.trace_mcp_server import _read_stdio_message
                with self.assertRaises(ValueError):
                    _read_stdio_message(io.BytesIO(b"Content-Length: -1\r\n\r\n"))
                with self.assertRaises(ValueError):
                    _read_stdio_message(io.BytesIO(b"Content-Length: 999999999\r\n\r\n"))
                body = b'{"jsonrpc":"2.0","id":7,"method":"ping"}'
                msg, framed = _read_stdio_message(
                    io.BytesIO(
                        b"Content-Type: application/json\r\n"
                        + f"Content-Length: {len(body)}\r\n\r\n".encode("ascii")
                        + body
                    )
                )
                self.assertTrue(framed)
                self.assertEqual(msg, {"jsonrpc": "2.0", "id": 7, "method": "ping"})
            finally:
                s.close()


if __name__ == "__main__":
    unittest.main()
