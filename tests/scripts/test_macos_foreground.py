#!/usr/bin/env python3
"""Unit tests for scripts/run_apps/macos_foreground.py."""
from __future__ import annotations

import sys
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from scripts.run_apps import macos_foreground as mf  # noqa: E402


_FAKE_HELPER_SOURCE = r"""
import json
import sys

cfg = json.loads(sys.argv[1])
print(json.dumps({
    "event": "ready",
    "ax_trusted": True,
    "prev_pid": 100,
    "prev_app": "Orca",
    "prev_fullscreen": True,
    "left_fullscreen_space": True,
    "space_switch_method": "activate_finder",
    "space_switch_steps": 0,
    "expected_title": cfg["expected_title"],
}), flush=True)

pgid = 0
for raw in sys.stdin:
    line = raw.strip()
    if line.startswith("attach "):
        pgid = int(line.split()[1])
        print(json.dumps({
            "event": "activated",
            "pid": 200,
            "window_id": 42,
            "pgid": pgid,
            "ok": True,
            "onscreen": True,
            "frontmost": True,
        }), flush=True)
    elif line.startswith("ensure"):
        print(json.dumps({
            "event": "ensured",
            "ok": True,
            "window_id": 42,
            "pid": 200,
            "onscreen": True,
            "frontmost": True,
        }), flush=True)
    elif line in ("stop", "stop_no_restore"):
        print(json.dumps({
            "event": "done",
            "restored_previous_app": line == "stop" and bool(cfg["restore_focus"]),
            "did_switch_focus": True,
            "activation_count": 1,
        }), flush=True)
        break
"""

_FAILING_HELPER_SOURCE = r"""
import sys
print("not json output", flush=True)
sys.stderr.write("simulated helper failure\n")
sys.stderr.flush()
sys.exit(3)
"""


class ResolveForegroundConfigTests(unittest.TestCase):
    def test_auto_enables_only_for_darwin_wine_non_dry_run(self) -> None:
        cfg = mf.resolve_foreground_config(
            cli_mode=None,
            cli_no_restore=False,
            env={},
            requires_wine=True,
            dry_run=False,
            platform="darwin",
        )
        self.assertTrue(cfg.enabled)
        self.assertEqual(cfg.mode, "auto")
        self.assertTrue(cfg.restore_focus)
        self.assertEqual(cfg.source, "default")

        self.assertFalse(
            mf.resolve_foreground_config(
                cli_mode=None,
                cli_no_restore=False,
                env={},
                requires_wine=False,
                platform="darwin",
            ).enabled
        )
        self.assertFalse(
            mf.resolve_foreground_config(
                cli_mode=None,
                cli_no_restore=False,
                env={},
                requires_wine=True,
                dry_run=True,
                platform="darwin",
            ).enabled
        )
        self.assertFalse(
            mf.resolve_foreground_config(
                cli_mode=None,
                cli_no_restore=False,
                env={},
                requires_wine=True,
                platform="linux",
            ).enabled
        )

    def test_precedence_cli_over_env_and_restore_flag(self) -> None:
        env_off = {mf.FOREGROUND_ENV: "off", mf.RESTORE_FOCUS_ENV: "0"}
        cfg_env = mf.resolve_foreground_config(
            cli_mode=None,
            cli_no_restore=False,
            env=env_off,
            requires_wine=True,
            platform="darwin",
        )
        self.assertFalse(cfg_env.enabled)
        self.assertEqual(cfg_env.source, mf.FOREGROUND_ENV)
        self.assertFalse(cfg_env.restore_focus)

        cfg_cli = mf.resolve_foreground_config(
            cli_mode="on",
            cli_no_restore=False,
            env=env_off,
            requires_wine=False,
            platform="darwin",
        )
        self.assertTrue(cfg_cli.enabled)
        self.assertEqual(cfg_cli.mode, "on")
        self.assertEqual(cfg_cli.source, "cli")
        self.assertFalse(cfg_cli.restore_focus)

        cfg_no_restore = mf.resolve_foreground_config(
            cli_mode="on",
            cli_no_restore=True,
            env={mf.RESTORE_FOCUS_ENV: "1"},
            requires_wine=True,
            platform="darwin",
        )
        self.assertFalse(cfg_no_restore.restore_focus)

    def test_boolean_aliases_and_invalid_value(self) -> None:
        self.assertTrue(
            mf.resolve_foreground_config(
                cli_mode=None,
                cli_no_restore=False,
                env={mf.FOREGROUND_ENV: "1"},
                requires_wine=False,
                platform="darwin",
            ).enabled
        )
        self.assertFalse(
            mf.resolve_foreground_config(
                cli_mode=None,
                cli_no_restore=False,
                env={mf.FOREGROUND_ENV: "false"},
                requires_wine=True,
                platform="darwin",
            ).enabled
        )
        with self.assertRaises(ValueError):
            mf.resolve_foreground_config(
                cli_mode="maybe",
                cli_no_restore=False,
                env={},
                requires_wine=True,
                platform="darwin",
            )


class ParseSymbolicHotkeysTests(unittest.TestCase):
    def test_extracts_only_enabled_valid_hotkeys(self) -> None:
        data = {
            "AppleSymbolicHotKeys": {
                "79": {
                    "enabled": True,
                    "value": {"parameters": [65535, 123, 8650752]},
                },
                "118": {
                    "enabled": False,
                    "value": {"parameters": [65535, 18, 262144]},
                },
            }
        }
        parsed = mf.parse_symbolic_hotkeys(data)
        self.assertEqual(parsed["move_left"], {"keycode": 123, "modifiers": 8650752})
        self.assertIsNone(parsed["desktop_1"])

    def test_rejects_malformed_plist_entries(self) -> None:
        self.assertEqual(
            mf.parse_symbolic_hotkeys(None),
            {"desktop_1": None, "move_left": None},
        )
        data = {
            "AppleSymbolicHotKeys": {
                "79": {
                    "enabled": True,
                    "value": {"parameters": [65535, True, 8650752]},
                },
                "118": {
                    "enabled": True,
                    "value": {"parameters": [65535, 18]},
                },
            }
        }
        self.assertEqual(
            mf.parse_symbolic_hotkeys(data),
            {"desktop_1": None, "move_left": None},
        )

    def test_missing_plist_path_returns_empty_hotkeys(self) -> None:
        parsed = mf.read_macos_space_hotkeys(Path("/nonexistent/symbolichotkeys.plist"))
        self.assertEqual(parsed, {"desktop_1": None, "move_left": None})


class MacOSForegroundControllerTests(unittest.TestCase):
    def test_mock_helper_lifecycle_and_restore(self) -> None:
        controller = mf.MacOSForegroundController(
            expected_title="X2",
            restore_focus=True,
            mode="auto",
            source="default",
            hotkeys={"desktop_1": None, "move_left": {"keycode": 123, "modifiers": 8650752}},
            helper_command=[sys.executable, "-c", _FAKE_HELPER_SOURCE],
        )
        self.assertTrue(controller.start())
        controller.attach_process_group(12345)
        ensured = controller.ensure_foreground(timeout_sec=2.0)
        self.assertIsNotNone(ensured)
        assert ensured is not None
        self.assertTrue(ensured["ok"])
        controller.stop()
        # Idempotent second stop
        controller.stop()

        summary = controller.summary()
        self.assertTrue(summary["enabled"])
        self.assertEqual(summary["ready"]["prev_app"], "Orca")
        self.assertEqual(summary["activations"][0]["pgid"], 12345)
        self.assertEqual(summary["ensured"][0]["window_id"], 42)
        self.assertTrue(summary["done"]["restored_previous_app"])
        self.assertEqual(summary["errors"], [])

    def test_stop_no_restore_override(self) -> None:
        controller = mf.MacOSForegroundController(
            expected_title="FFXiBench",
            restore_focus=True,
            hotkeys={"desktop_1": None, "move_left": None},
            helper_command=[sys.executable, "-c", _FAKE_HELPER_SOURCE],
        )
        self.assertTrue(controller.start())
        controller.stop(restore_focus=False)
        summary = controller.summary()
        self.assertFalse(summary["done"]["restored_previous_app"])

    def test_helper_failure_is_contained(self) -> None:
        controller = mf.MacOSForegroundController(
            expected_title="X2",
            hotkeys={"desktop_1": None, "move_left": None},
            start_timeout_sec=3.0,
            helper_command=[sys.executable, "-c", _FAILING_HELPER_SOURCE],
        )
        self.assertFalse(controller.start())
        self.assertIsNone(controller.ensure_foreground(timeout_sec=0.5))
        controller.stop()
        summary = controller.summary()
        self.assertTrue(summary["errors"])
        self.assertIn("simulated helper failure", summary["stderr_tail"])


if __name__ == "__main__":
    unittest.main()
