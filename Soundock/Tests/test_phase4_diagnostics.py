import csv
import io
import importlib.util
from pathlib import Path
import unittest
from unittest import mock

MODULE_PATH = Path(__file__).parents[1] / "Scripts" / "analyze-phase4-diagnostics.py"
SPEC = importlib.util.spec_from_file_location("phase4_diagnostics", MODULE_PATH)
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


class Phase4DiagnosticsTests(unittest.TestCase):
    def row(self, second, generation=1, fill=100, write=0, read=0):
        row = {"schema_version": "4", "session_id": "session", "monotonic_ns": str(second * 1_000_000_000)}
        row.update({
            "input_state": "running", "tap_state": "Running",
            "system_capture_mode": "global", "virtual_input_consumer_detection": "auto",
            "microphone_selected": "1", "global_tap_enabled": "1",
            "mixed_consumer_active": "1",
        })
        for ring in MODULE.RINGS:
            row.update({
                f"{ring}_valid": "1",
                f"{ring}_generation": str(generation),
                f"{ring}_capacity": "1000",
                f"{ring}_fill": str(fill),
                f"{ring}_write_index": str(write),
                f"{ring}_read_index": str(read),
                f"{ring}_underrun": "0",
                f"{ring}_overrun": "0",
                f"{ring}_discarded": "0",
            })
        return row

    def test_cli_accepts_v4_and_v5_csv(self):
        for version in ("4", "5"):
            with self.subTest(version=version):
                rows = []
                for second in (0, 1):
                    row = dict.fromkeys(MODULE.REQUIRED_COLUMNS, "")
                    row.update(self.row(second, write=48_000 * second, read=48_000 * second))
                    row["schema_version"] = version
                    if version == "5":
                        row["driver_ready_generation"] = "1"
                    rows.append(row)
                source = io.StringIO()
                writer = csv.DictWriter(source, fieldnames=rows[0].keys())
                writer.writeheader()
                writer.writerows(rows)
                source.seek(0)
                output = io.StringIO()
                with mock.patch.object(Path, "open", return_value=source), \
                     mock.patch("sys.argv", ["analyze", "input.csv", "--warmup-seconds", "0"]), \
                     mock.patch("sys.stdout", output):
                    MODULE.main()
                self.assertIn('"consumer_frames_per_second": 48000.0', output.getvalue())

    def test_rates_slope_ppm_and_prediction(self):
        rows = [self.row(second, fill=100 + second, write=48_000 * second,
                         read=47_999 * second) for second in range(3)]
        summary = MODULE.analyze(rows, warmup_seconds=0)["rings"]["mixed"][0]
        self.assertEqual(summary["producer_frames_per_second"], 48_000)
        self.assertEqual(summary["consumer_frames_per_second"], 47_999)
        self.assertAlmostEqual(summary["fill_frames"]["slope_per_minute"], 60)
        self.assertAlmostEqual(summary["producer_consumer_rate_difference_ppm"], 20.833333)
        self.assertAlmostEqual(summary["predicted_seconds_to_xrun"], 898)

    def test_generation_and_gap_split_segments(self):
        rows = [self.row(0), self.row(1), self.row(2, generation=2), self.row(10, generation=2)]
        segments = MODULE.split_segments(rows, "mixed")
        self.assertEqual([len(segment) for segment in segments], [2, 1, 1])

    def test_inactive_samples_are_not_summarized(self):
        rows = [self.row(0), self.row(1)]
        for row in rows:
            row["input_state"] = "stopped"
        self.assertEqual(MODULE.analyze(rows, 0)["rings"]["mixed"], [])

    def test_invalid_snapshot_splits_and_is_not_summarized(self):
        rows = [self.row(0), self.row(1)]
        rows[0]["mixed_valid"] = "0"
        self.assertEqual(MODULE.analyze(rows, 0)["rings"]["mixed"], [])

    def test_system_only_mode_keeps_mixed_input_active(self):
        rows = [self.row(0, write=0, read=0), self.row(1, write=48_000, read=48_000)]
        for row in rows:
            row["microphone_selected"] = "0"
        self.assertEqual(len(MODULE.analyze(rows, 0)["rings"]["mixed"]), 1)

    def test_discard_splits_segment_and_is_removed_from_consumer_rate(self):
        rows = [self.row(0, write=0, read=0), self.row(1, write=48_000, read=48_000)]
        rows[1]["mixed_read_index"] = "52000"
        rows[1]["mixed_discarded"] = "4000"
        self.assertEqual(MODULE.split_segments(rows, "mixed"), [[rows[0]], [rows[1]]])


if __name__ == "__main__":
    unittest.main()
