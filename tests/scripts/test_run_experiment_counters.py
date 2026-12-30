"""The final renderer and bridge snapshots can follow partial game output."""

from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from scripts.run_apps import run_experiment  # noqa: E402


class ExperimentCounterTests(unittest.TestCase):
    def test_sfiv_autorun_requires_a_confirmed_enter(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "dxmt9.log"
            for mode in ("direct", "menu", "auto"):
                log.write_text(f"[sfiv] launch={mode}\n")
                self.assertEqual(run_experiment.scan_log_for_failures(log),
                                 ["SFIV menu start was not sent"] if mode == "auto" else [])
            log.write_text("[sfiv] launch=auto\n[sfiv] menu-enter=sent\n")
            self.assertEqual(run_experiment.scan_log_for_failures(log), [])

    def test_sfiv_result_save_failure_is_flagged(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "dxmt9.log"
            for line in (
                "[sfiv-result] status=saved file=sfiv_result.txt bytes=229\n",
                "[sfiv-result] status=skipped reason=window-not-foreground\n",
            ):
                log.write_text(line)
                self.assertEqual(run_experiment.scan_log_for_failures(log), [])
            log.write_text("[sfiv-result] status=fail stage=save reason=result-file-missing\n")
            self.assertEqual(run_experiment.scan_log_for_failures(log), ["SFIV result save failed"])

    def test_tlr_autorun_requires_a_confirmed_start(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "dxmt9.log"
            for mode in ("menu", "auto"):
                log.write_text(f"[tlr] launch={mode} resolution=1280x720\n")
                self.assertEqual(run_experiment.scan_log_for_failures(log),
                                 ["TLR benchmark start was not sent"] if mode == "auto" else [])
            log.write_text("[tlr] launch=auto resolution=1280x720\n[tlr] menu-start=sent xy=150,350\n")
            self.assertEqual(run_experiment.scan_log_for_failures(log), [])

    def test_heaven_autorun_requires_phoronix_marker(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "dxmt9.log"
            for mode in ("demo", "auto"):
                log.write_text(f"[heaven] launch={mode} quality=high resolution=1280x720\n")
                self.assertEqual(
                    run_experiment.scan_log_for_failures(log),
                    ["Heaven benchmark start was not confirmed"] if mode == "auto" else [],
                )
            log.write_text(
                "[heaven] launch=auto quality=high resolution=1280x720\n"
                "[heaven] phoronix=running\n"
            )
            self.assertEqual(run_experiment.scan_log_for_failures(log), [])

    def test_wine_debugger_fault_is_not_an_idle_result_window(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "dxmt9.log"
            log.write_bytes(
                b"trace:seh:dispatch_exception code=c0000005\n"
                b"[dxmt9-perf] present_encoded=14921\n"
            )
            self.assertEqual(run_experiment.scan_log_for_failures(log), [])
            with log.open("ab") as out:
                out.write(b"\xffwine: Unhandled page fault on read access to 00000048 "
                          b"at address 004C4F8E (thread 011c), starting debugger...\r\n")
            self.assertEqual(run_experiment.scan_log_for_failures(log), ["wine: Unhandled page fault"])
            self.assertEqual(run_experiment.extract_dxmt9_perf_counters(log), {"present_encoded": 14921})

    def test_latest_snapshots_after_game_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "dxmt9.log"
            log.write_bytes(
                b"[dxmt9-bridge-perf] bridge_total=6 bridge_query=0\n"
                b"[dxmt9-perf] present_encoded=60\n"
                b"ERROR: OA not initialized.\r\n"
                b"E[dxmt9-bridge-perf] bridge_total=78492 bridge_query=3077 "
                b"bridge_query_get_data=1\r\n"
                b"app_id=12[dxmt9-perf] present_encoded=5704 gpu_command_buffer_time_ms=93.25\n"
                b"[dxmt9-bridge-perf-opcodes] bridge_query=99\n"
                b"[dxmt9-perf-frame frame=1 present_encoded=1]\n"
            )
            self.assertEqual(
                run_experiment.extract_dxmt9_bridge_counters(log),
                {"bridge_total": 78492, "bridge_query": 3077, "bridge_query_get_data": 1},
            )
            self.assertEqual(
                run_experiment.extract_dxmt9_perf_counters(log),
                {"present_encoded": 5704, "gpu_command_buffer_time_ms": 93.25},
            )


if __name__ == "__main__":
    unittest.main()
