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

    def test_phase_and_client_summary_from_unordered_records(self):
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
            {"source": "marker", "unix_time": 3.0, "event": "end", "phase": "meet"},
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
            {"source": "marker", "unix_time": 1.0, "event": "start", "phase": "meet"},
        ]
        with tempfile.TemporaryDirectory() as temporary:
            path = pathlib.Path(temporary) / "timeline.jsonl"
            path.write_text("\n".join(json.dumps(value) for value in values))
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                self.assertEqual(ANALYZER.main(["analyzer", str(path)]), 0)
        row = next(line.split("\t") for line in output.getvalue().splitlines()
                   if "app_to_driver_client:" in line)
        self.assertEqual(row[:2], ["meet", "app_to_driver_client:7:pid=9:incarnation=11"])
        self.assertEqual(dict(field.split("=", 1) for field in row[2:]), {
            "fill": "1..2", "underrun": "0", "overrun": "3",
            "discard": "4", "write": "10", "read": "8",
        })

    def test_input_metrics_remain_separate_when_order_changes(self):
        values = [{"source": "marker", "unix_time": 1, "event": "start", "phase": "p"}]
        for time, inputs in (
            (2, [(1, 100), (2, 1000)]),
            (3, [(2, 1200), (1, 150)]),
        ):
            values.append({
                "source": "soundock-app",
                "unix_time": time,
                "inputs": [
                    {"device_key": key, "common_mix": {"frames": frames}}
                    for key, frames in inputs
                ],
            })
        values.append({"source": "marker", "unix_time": 4, "event": "end", "phase": "p"})
        with tempfile.TemporaryDirectory() as temporary:
            path = pathlib.Path(temporary) / "timeline.jsonl"
            path.write_text("\n".join(json.dumps(value) for value in values))
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                self.assertEqual(ANALYZER.main(["analyzer", str(path)]), 0)
        rows = {row[1]: row for row in
                (line.split("\t") for line in output.getvalue().splitlines())
                if len(row) > 2 and row[1].startswith("input:")}
        self.assertEqual(rows["input:1:common_mix"][2], "50")
        self.assertEqual(rows["input:2:common_mix"][2], "200")


if __name__ == "__main__":
    unittest.main()
