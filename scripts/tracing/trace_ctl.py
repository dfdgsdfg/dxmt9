#!/usr/bin/env python3
"""Thin CLI for the dxmt9.trace.control.v1 AF_UNIX control plane and sidecar."""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from scripts.tracing.control_client import (  # noqa: E402
    ControlClient,
    ControlError,
    discover_sessions,
)
from scripts.tracing.tracing_sidecar import (  # noqa: E402
    DEFAULT_MIN_FREE_MB,
    SidecarConfig,
    run_sidecar,
)


def _resolve_socket(args: argparse.Namespace) -> Path:
    if args.socket:
        return Path(args.socket)
    sessions = discover_sessions(args.runtime_dir)
    if args.pid is not None:
        for item in sessions:
            if item.get("pid") == args.pid:
                return Path(item["socket_path"])
        raise ControlError(f"no control socket found for pid={args.pid}")
    if len(sessions) == 1:
        return Path(sessions[0]["socket_path"])
    if not sessions:
        raise ControlError("no active dxmt9 control sessions found")
    raise ControlError("multiple sessions active; specify --socket or --pid")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Control live dxmt9 triggered capture")
    parser.add_argument("--runtime-dir", type=Path, default=None)
    parser.add_argument("--socket", type=Path, default=None)
    parser.add_argument("--pid", type=int, default=None)
    sub = parser.add_subparsers(dest="cmd", required=True)

    sub.add_parser("discover", help="List active dxmt9 control sockets")
    sub.add_parser("status", help="Query live trigger and capture status")

    arm_p = sub.add_parser("arm", help="Arm trigger rules")
    arm_group = arm_p.add_mutually_exclusive_group(required=True)
    arm_group.add_argument("--rules", help="Semicolon-separated trigger spec string")
    arm_group.add_argument("--rules-json", type=Path, help="Path to JSON array of rule objects")

    sub.add_parser("disarm", help="Disarm all trigger rules")

    fire_p = sub.add_parser("fire", help="Trigger an immediate manual capture/dump")
    fire_p.add_argument("--duration-ms", type=int, default=5000)
    fire_p.add_argument("--post-trigger-ms", type=int, default=1000)
    fire_p.add_argument("--reason", default="cli_manual")
    fire_p.add_argument("--actions", default=None, help="Comma-separated: perfetto,flight,signpost,control")

    sub.add_parser("stop", help="Stop and finalize active Perfetto session")

    watch_p = sub.add_parser("watch", help="Stream push events from the control socket")
    watch_p.add_argument("--max-events", type=int, default=0, help="Exit after N events (0=unbounded)")

    side_p = sub.add_parser("sidecar", help="Run external xctrace sidecar against a live socket")
    side_p.add_argument("--output", required=True, type=Path)
    side_p.add_argument("--receipt", type=Path, default=None)
    side_p.add_argument("--mode", choices=("attach-on-trigger", "window-pretrigger"), default="attach-on-trigger")
    side_p.add_argument("--template", default="Time Profiler")
    side_p.add_argument("--window-sec", type=int, default=10)
    side_p.add_argument("--post-trigger-ms", type=int, default=1000)
    side_p.add_argument("--duration-ms", type=int, default=5000)
    side_p.add_argument("--save-timeout-sec", type=float, default=30.0)
    side_p.add_argument("--min-free-mb", type=int, default=DEFAULT_MIN_FREE_MB)
    side_p.add_argument("--require-fire", action="store_true")

    args = parser.parse_args(argv)
    try:
        if args.cmd == "discover":
            print(json.dumps(discover_sessions(args.runtime_dir), indent=2, sort_keys=True))
            return 0
        sock = _resolve_socket(args)
        if args.cmd == "sidecar":
            receipt_path = args.receipt or Path(str(args.output) + ".sidecar-receipt.json")
            receipt = run_sidecar(SidecarConfig(
                socket_path=sock,
                output_trace=args.output,
                receipt_path=receipt_path,
                mode=args.mode,
                template=args.template,
                window_sec=args.window_sec,
                post_trigger_ms=args.post_trigger_ms,
                duration_ms=args.duration_ms,
                save_timeout_sec=args.save_timeout_sec,
                min_free_mb=args.min_free_mb,
                require_fire=args.require_fire,
            ))
            print(json.dumps(receipt, indent=2, sort_keys=True))
            return 0 if receipt["status"] in ("complete", "not_fired") else 1

        with ControlClient(sock) as client:
            if args.cmd == "status":
                print(json.dumps(client.status(), indent=2, sort_keys=True))
            elif args.cmd == "arm":
                if args.rules is not None:
                    res = client.arm_triggers(rules_text=args.rules)
                else:
                    loaded = json.loads(args.rules_json.read_text(encoding="utf-8"))
                    res = client.arm_triggers(rules=loaded)
                print(json.dumps(res, indent=2, sort_keys=True))
            elif args.cmd == "disarm":
                print(json.dumps(client.disarm_triggers(), indent=2, sort_keys=True))
            elif args.cmd == "fire":
                actions = [a.strip() for a in args.actions.split(",") if a.strip()] if args.actions else None
                res = client.fire_now(
                    duration_ms=args.duration_ms,
                    post_trigger_ms=args.post_trigger_ms,
                    actions=actions,
                    reason=args.reason,
                )
                print(json.dumps(res, indent=2, sort_keys=True))
            elif args.cmd == "stop":
                print(json.dumps(client.stop_capture(), indent=2, sort_keys=True))
            elif args.cmd == "watch":
                count = 0
                for event in client.iter_events():
                    print(json.dumps(event, sort_keys=True), flush=True)
                    count += 1
                    if args.max_events > 0 and count >= args.max_events:
                        break
        return 0
    except (ControlError, OSError, ValueError, json.JSONDecodeError) as exc:
        print(f"trace_ctl error: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
