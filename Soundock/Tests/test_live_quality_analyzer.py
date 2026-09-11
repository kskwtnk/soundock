import contextlib
import importlib.util
import io
import json
import math
import pathlib
import tempfile
import unittest

SCRIPT = pathlib.Path(__file__).parents[1] / "Scripts" / "analyze-live-quality-diagnostics.py"
SPEC = importlib.util.spec_from_file_location("live_quality_analyzer", SCRIPT)
ANALYZER = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(ANALYZER)


class LiveQualityAnalyzerTests(unittest.TestCase):
    def test_interval_metrics_use_counter_deltas(self):
        records = [
            {
                "unix_time": 10.0,
                "callbacks": 2,
                "frames": 200,
                "analyzed_samples": 400,
                "square_sum": 4.0,
                "last_callback_peak": 0.2,
                "silent_frames": 10,
                "max_silent_run_frames": 4,
            },
            {
                "unix_time": 12.0,
                "callbacks": 4,
                "frames": 300,
                "analyzed_samples": 600,
                "square_sum": 6.0,
                "last_callback_peak": 0.4,
                "silent_frames": 12,
                "max_silent_run_frames": 5,
            },
        ]
        summary = ANALYZER.metric_summary(records)
        self.assertEqual(summary["frames"], 100)
        self.assertEqual(summary["silent_frames"], 2)
        self.assertAlmostEqual(summary["effective_frame_rate"], 50)
        self.assertAlmostEqual(summary["interval_rms"], math.sqrt(2 / 200))
        self.assertEqual(summary["interval_peak"], 0.4)

    def test_load_and_phase_markers(self):
        # The fixture keeps each process in a separate file, concatenates the
        # files after capture, and relies on load() to restore timestamp order.
        values = [
            {"source": "virtual-input-probe", "unix_time": 2.0},
            {"source": "soundock-app", "unix_time": 2.5},
            {"source": "marker", "unix_time": 1.0, "event": "start", "phase": "meet"},
            {"source": "marker", "unix_time": 3.0, "event": "end", "phase": "meet"},
        ]
        with tempfile.TemporaryDirectory() as temporary:
            path = pathlib.Path(temporary) / "timeline.jsonl"
            path.write_text("\n".join(json.dumps(value) for value in values))
            loaded = ANALYZER.load(path)
        self.assertEqual(ANALYZER.intervals(loaded), [("meet", 1.0, 3.0)])

    def test_per_client_ring_summary(self):
        ring_before = {
            "fill_frames": 1,
            "underrun_frames": 0,
            "overrun_frames": 2,
            "discarded_frames": 3,
            "write_frame_index": 10,
            "read_frame_index": 8,
        }
        ring_after = {
            "fill_frames": 2,
            "underrun_frames": 0,
            "overrun_frames": 5,
            "discarded_frames": 7,
            "write_frame_index": 20,
            "read_frame_index": 16,
        }
        values = [
            {"source": "marker", "unix_time": 1.0, "event": "start", "phase": "meet"},
            {
                "source": "soundock-app",
                "unix_time": 1.5,
                "app_to_driver_client_rings": [
                    {"client_id": 7, "pid": 9, "incarnation": 11, "ring": ring_before}
                ],
            },
            {
                "source": "soundock-app",
                "unix_time": 2.5,
                "app_to_driver_client_rings": [
                    {"client_id": 7, "pid": 9, "incarnation": 11, "ring": ring_after}
                ],
            },
            {"source": "marker", "unix_time": 3.0, "event": "end", "phase": "meet"},
        ]
        with tempfile.TemporaryDirectory() as temporary:
            path = pathlib.Path(temporary) / "timeline.jsonl"
            path.write_text("\n".join(json.dumps(value) for value in values))
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                self.assertEqual(ANALYZER.main(["analyzer", str(path)]), 0)
        self.assertIn(
            "meet\tapp_to_driver_client:7:pid=9:incarnation=11"
            "\tfill=1..2\tunderrun=0\toverrun=3\tdiscard=4\twrite=10\tread=8",
            output.getvalue(),
        )


if __name__ == "__main__":
    unittest.main()
