"""The final renderer and bridge snapshots can follow partial game output."""

from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from scripts.run_apps import run_experiment  # noqa: E402


class ExperimentCounterTests(unittest.TestCase):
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
