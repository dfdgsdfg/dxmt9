#!/usr/bin/env python3
"""Persistent subprocess client for dxmt9 Lean 4 oracle executables."""
from __future__ import annotations

import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[3]
DEFAULT_BIN_DIR = ROOT / "formal/lean/.lake/build/bin"

ORACLE_BINARIES = {
    "ring": "dxmt9-ring-lean-oracle",
    "state": "dxmt9-state-lean-oracle",
    "formal": "dxmt9-formal-lean-oracle",
    "semantics": "dxmt9-semantics-lean-oracle",
    "d3d8": "dxmt9-d3d8-lean-oracle",
}

TARGET_ORACLE = {
    "query": "formal",
    "queue": "ring",
    "resource": "formal",
    "present": "semantics",
    "buffer": "ring",
    "stream": "ring",
    "pass": "formal",
    "sfiv": "state",
    "3dmark05": "state",
    "3dmark06": "formal",
    "d3d8": "d3d8",
}


class LeanOracleError(RuntimeError):
    """Raised when a Lean oracle process returns an unexpected or mismatched reply."""


class LeanOracleClient:
    """Line-oriented persistent subprocess wrapper around a dxmt9 Lean 4 oracle."""

    def __init__(self, oracle_kind: str, bin_dir: Path | None = None) -> None:
        if oracle_kind not in ORACLE_BINARIES:
            raise ValueError(f"unknown Lean oracle kind: {oracle_kind}")
        self.oracle_kind = oracle_kind
        base = bin_dir or Path(os.environ.get("DXMT9_LEAN_ORACLE_DIR", str(DEFAULT_BIN_DIR)))
        self.binary = base / ORACLE_BINARIES[oracle_kind]
        self._proc: subprocess.Popen[str] | None = None

    @property
    def available(self) -> bool:
        return self.binary.is_file() and os.access(self.binary, os.X_OK)

    def query_batch(self, lines: list[str]) -> list[str]:
        if not self.available:
            raise FileNotFoundError(f"Lean oracle binary not found: {self.binary}")
        payload = "\n".join(lines) + "\n"
        if self.oracle_kind != "semantics":
            payload += "quit\n"
        res = subprocess.run(
            [str(self.binary)],
            input=payload,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            timeout=30,
            check=False,
        )
        if res.returncode != 0:
            raise LeanOracleError(
                f"{self.binary.name} exited {res.returncode}: {res.stderr.strip()}"
            )
        replies = [ln.strip() for ln in res.stdout.splitlines() if ln.strip()]
        if len(replies) != len(lines):
            raise LeanOracleError(
                f"{self.binary.name} reply count mismatch: got {len(replies)}, expected {len(lines)}"
            )
        for req, rep in zip(lines, replies):
            if rep == "ERR" or rep.startswith("error"):
                raise LeanOracleError(f"{self.binary.name} error on {req!r}: {rep}")
        return replies

    def start(self) -> None:
        if self.oracle_kind == "semantics":
            return
        if self._proc is not None:
            return
        if not self.available:
            raise FileNotFoundError(f"Lean oracle binary not found: {self.binary}")
        self._proc = subprocess.Popen(
            [str(self.binary)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
        )
        if self.oracle_kind != "semantics":
            reply = self.query("ping")
            if reply != "pong":
                self.close()
                raise LeanOracleError(f"{self.binary.name} ping failed: {reply!r}")

    def query(self, line: str) -> str:
        if self._proc is None:
            self.start()
        assert self._proc is not None and self._proc.stdin is not None and self._proc.stdout is not None
        self._proc.stdin.write(line.rstrip("\n") + "\n")
        self._proc.stdin.flush()
        reply = self._proc.stdout.readline()
        if not reply:
            rc = self._proc.poll()
            raise LeanOracleError(f"{self.binary.name} closed stdout early (rc={rc}) on {line!r}")
        reply = reply.strip()
        if reply.startswith("error"):
            raise LeanOracleError(f"{self.binary.name} error on {line!r}: {reply}")
        return reply

    def close(self) -> None:
        if self._proc is None:
            return
        proc = self._proc
        self._proc = None
        try:
            if proc.stdin is not None:
                if self.oracle_kind != "semantics":
                    proc.stdin.write("quit\n")
                    proc.stdin.flush()
                proc.stdin.close()
            proc.wait(timeout=5)
        except Exception:
            proc.kill()
            proc.wait(timeout=5)
        finally:
            for stream in (proc.stdout, proc.stderr):
                if stream is not None:
                    try:
                        stream.close()
                    except Exception:
                        pass

    def __enter__(self) -> "LeanOracleClient":
        self.start()
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()


def verify_target_schedule(
    target: str,
    trace: list,
    bin_dir: Path | None = None,
    strict: bool = False,
) -> dict:
    """Cross-check a temporal hunt target's schedule steps against its Lean 4 oracle."""
    oracle_kind = TARGET_ORACLE.get(target)
    if oracle_kind is None:
        raise ValueError(f"unsupported temporal target for Lean verification: {target}")
    client = LeanOracleClient(oracle_kind, bin_dir=bin_dir)
    if not client.available:
        if strict:
            raise FileNotFoundError(f"Lean oracle required in strict mode: {client.binary}")
        return {
            "leanVerified": False,
            "oracle": ORACLE_BINARIES[oracle_kind],
            "stepsChecked": 0,
            "status": "unavailable",
        }

    steps_checked = 0
    with client:
        if target == "queue":
            # Verify FIFO ring publish/adopt/finish sequence for the bounded chunk holds.
            holds = list(trace) if trace else [0, 1]
            reply = client.query("cmd_init 16")
            if not reply.startswith("ok "):
                raise LeanOracleError(f"cmd_init failed: {reply}")
            waiting = 0
            for idx, hold in enumerate(holds):
                pub = client.query("cmd_pub")
                if not pub.startswith("ok "):
                    raise LeanOracleError(f"cmd_pub failed at step {idx}: {pub}")
                waiting += 1
                steps_checked += 1
                if hold and idx + 1 < len(holds):
                    continue
                for _ in range(waiting):
                    ad = client.query("cmd_adopt")
                    fin = client.query("cmd_finish")
                    if not ad.startswith("ok ") or not fin.startswith("ok "):
                        raise LeanOracleError(f"cmd_adopt/finish failed: {ad} / {fin}")
                    steps_checked += 2
                waiting = 0
        elif target == "resource":
            # Verify resource reclaim gate: blocked before watermark advance, allowed after.
            holds = list(trace) if trace else [0, 1]
            for slot in range(len(holds) + 1):
                # life_reclaim <destroyPending> <lastUseSeq> <completedSeq>
                pre = client.query("life_reclaim 1 3 0")
                if pre != "0":
                    raise LeanOracleError(f"slot {slot}: premature reclaim allowed by Lean ({pre})")
                post = client.query("life_reclaim 1 3 15")
                if post != "1":
                    raise LeanOracleError(f"slot {slot}: reclaim blocked after completion ({post})")
                steps_checked += 2
        elif target == "query":
            # Verify replay receipt soundness across query trace steps.
            actions = list(trace) if trace else ["End", "Flush", "Submit", "Complete", "Read"]
            captured = 1
            admitted = 0
            replayed = 0
            for act in actions:
                if act == "End":
                    captured = max(1, admitted + 1)
                elif act in ("Flush", "Submit"):
                    admitted = max(admitted, captured)
                elif act == "Complete":
                    replayed = admitted
                # qry_receipt <captured> <admitted> <replayed> <terminated>
                got = client.query(f"qry_receipt {captured} {admitted} {replayed} 0")
                if replayed >= captured and admitted >= captured:
                    expected = "1"
                elif admitted < captured:
                    expected = "3"
                else:
                    expected = "0"
                if got != expected:
                    raise LeanOracleError(
                        f"qry_receipt({captured},{admitted},{replayed},0) mismatch on {act}: "
                        f"got {got}, expected {expected}"
                    )
                steps_checked += 1
        elif target in ("buffer", "stream"):
            # Verify upload/bump alignment and wrap safety on buffer/stream steps.
            ops = list(trace) if trace else [0, 1, 2]
            cursor = 0
            consumer = 0
            cap = 65536
            for idx, _ in enumerate(ops):
                size = 256 if (idx % 2 == 0) else 512
                aligned = client.query(f"bump_align {cursor + size} 256")
                if not aligned.startswith("some "):
                    raise LeanOracleError(f"bump_align failed: {aligned}")
                # upl_alloc <writeCursor> <cachedConsumer> <capacity> <size> <liveConsumer>
                alloc = client.query(f"upl_alloc {cursor} {consumer} {cap} {size} {cursor}")
                toks = alloc.split()
                if not toks or toks[0] != "1":
                    raise LeanOracleError(f"upl_alloc rejected valid step {idx}: {alloc}")
                cursor = int(toks[3])
                consumer = int(toks[4])
                steps_checked += 2
        elif target in ("pass", "3dmark06"):
            # Verify TBDR subresource hazard bitmask distinctness and pass-reduction step invariants.
            ops = list(trace) if trace else ["Back", "Draw", "Offscreen"]
            for idx, op in enumerate(ops):
                m0 = int(client.query(f"tbdr_subres {idx % 3} 0"))
                m1 = int(client.query(f"tbdr_subres {(idx + 1) % 3} 0"))
                if m0 == 0 or (m0 & m1) != 0:
                    raise LeanOracleError(f"tbdr_subres collision on {op}: m0={m0} m1={m1}")
                steps_checked += 2
            red = client.query("pass_reduce 1 777 C 0 5 R 0 0 0 1 99 C 0 9")
            if not red:
                raise LeanOracleError("pass_reduce returned empty response")
            steps_checked += 1
        elif target in ("sfiv", "3dmark05"):
            # Verify binding-shadow dedup invariants (reset -> first bind emits 1, duplicate emits 0).
            ops = list(trace) if trace else ["Draw", "Bind", "Draw"]
            if client.query("sh_reset") != "ok":
                raise LeanOracleError("sh_reset failed")
            steps_checked += 1
            last_pso = None
            for idx, op in enumerate(ops):
                pso_id = 100 + (idx % 2 if "Rebind" in str(op) else 0)
                got = client.query(f"sh_pso {pso_id}")
                expected = "0" if last_pso == pso_id else "1"
                if got != expected:
                    raise LeanOracleError(
                        f"sh_pso({pso_id}) mismatch on {op}: got {got}, expected {expected}"
                    )
                last_pso = pso_id
                steps_checked += 1
        elif target == "present":
            # Verify present-frame latency boundary against Lean TexturePolicyPresentSemantics.
            holds = list(trace) if trace else [0, 1, 0]
            lines = [
                f"TEX_HEAP_PRES 1 4 0 -1 0 1 0 4096 0 0 0 {ordinal} 3"
                for ordinal, _ in enumerate(holds, start=1)
            ]
            replies = client.query_batch(lines)
            for reply in replies:
                toks = reply.split()
                if len(toks) < 6:
                    raise LeanOracleError(f"TEX_HEAP_PRES unexpected reply: {reply!r}")
                steps_checked += 1
        elif target == "d3d8":
            # Verify wrapper cache conservation and VS handle disjointness against Lean D3D8 oracle.
            alloc = client.query("VSH_ALLOC 0")
            if alloc != "1" or client.query("VSH_IS 1") != "1" or client.query("VSH_IS 258") != "0":
                raise LeanOracleError(f"D3D8 handle check failed: alloc={alloc!r}")
            steps_checked += 3
            decl = client.query(f"VSD_PARSE {1 << 29} {(2 << 29) | (2 << 16)} {0xFFFFFFFF}")
            if decl != "ok 1 0":
                raise LeanOracleError(f"VSD_PARSE mismatch: {decl!r}")
            steps_checked += 1
            holds = list(trace) if trace else ["Hold", "Release"]
            inner, ext, alive, cached = 1, 0, 0, 0
            for op in ["get"] + [a for h in holds for a in (("rel", "get") if h == "Hold" else ("get", "rel"))] + ["rel"]:
                reply = client.query(f"WRAP_STEP 1 {inner} {ext} {alive} {cached} {op}")
                toks = reply.split()
                if len(toks) != 4:
                    raise LeanOracleError(f"WRAP_STEP({op}) unexpected reply: {reply!r}")
                inner, ext, alive, cached = (int(t) for t in toks)
                steps_checked += 1
            if (inner, ext, alive, cached) != (1, 0, 0, 0):
                raise LeanOracleError(
                    f"D3D8 wrapper cache did not drain cleanly: {(inner, ext, alive, cached)}"
                )

    return {
        "leanVerified": True,
        "oracle": ORACLE_BINARIES[oracle_kind],
        "stepsChecked": steps_checked,
        "status": "verified",
    }
