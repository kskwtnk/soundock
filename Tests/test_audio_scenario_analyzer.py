import importlib.util
import pathlib
import unittest


SCRIPT = pathlib.Path(__file__).parents[1] / "Scripts" / "analyze-audio-scenario.py"
SPEC = importlib.util.spec_from_file_location("audio_scenario_analyzer", SCRIPT)
ANALYZER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(ANALYZER)

RATE = 48000
WINDOW = RATE // 20


def recording(marks, segments):
    """marks: {event: seconds}; segments: [(start s, end s, tones)]."""
    end = max(marks.values())
    windows = int(round(end * 20))
    values = {
        "status": 0, "frames": int(end * RATE), "rendered_frames": int(end * RATE),
        "nonfinite": 0, "window_frames": WINDOW, "windows": windows,
        "input_timestamp_gaps": 0, "input_timestamps_missing": 0,
        "output_timestamp_gaps": 0, "output_timestamps_missing": 0,
    }
    for event, seconds in marks.items():
        values[f"mark_{event}"] = int(seconds * RATE)
    for window in range(windows):
        time = window / 20
        tones = next((tones for start, stop, tones in segments if start <= time < stop), ())
        for tone in (440, 660, 1000):
            values[f"w{window}_{tone}"] = 0.006 if tone in tones else 0.0
    return values


def scenario():
    a = recording(
        {"a-start": 0, "b-open": 4, "b-start": 5, "b-tone-on": 9, "b-quit": 13,
         "a-again": 16, "a-stop": 20},
        [(0, 0.5, ()), (0.5, 4, (1000,)),
         (4, 4.6, (1000,)), (4.6, 5.2, ()), (5.2, 9, (1000,)),  # B opens before ready
         (9, 9.1, (1000,)), (9.1, 13, (660, 1000)),  # B tone latency
         (13, 14, ()), (14, 20, (1000,))])           # B quits: rebuild, then A only
    b = recording(
        {"b-start": 0, "b-tone-on": 4, "b-quit": 8},
        [(0, 0.3, ()), (0.3, 8, (440, 1000))])
    return {"A": a, "B": b}


class AudioScenarioAnalyzerTests(unittest.TestCase):
    def test_complete_scenario_passes_with_transitions(self):
        ok, rows, problems = ANALYZER.evaluate(scenario())
        self.assertTrue(ok, ANALYZER.report(scenario(), ok, rows, problems))
        self.assertEqual(len(rows), 7)
        recoveries = {(stage, name): recovery for stage, name, _, recovery, _ in rows}
        self.assertAlmostEqual(recoveries[("2 B started", "A")], 1.2)
        self.assertAlmostEqual(recoveries[("4 B stopped", "A")], 1.0)

    def test_dropout_while_b_opens_input_belongs_to_stage_two(self):
        # The rebuild starts after b-open but before B reports ready.
        results = scenario()
        self.assertEqual(results["A"]["w95_1000"], 0.0)
        ok, rows, _ = ANALYZER.evaluate(results)
        self.assertTrue(next(row for row in rows if row[:2] == ("1 A only", "A"))[2])
        results["A"]["w79_1000"] = 0.0  # just before b-open: no settle allowance
        self.assertFalse(ANALYZER.evaluate(results)[0])
        # A glitch inside a transition settle limit is tolerated.
        results = scenario()
        results["A"]["w110_1000"] = 0.0
        self.assertTrue(ANALYZER.evaluate(results)[0])

    def test_slow_b_preparation_does_not_count_as_a_transition(self):
        # B takes 2.2 s to launch and prepare, all within A's stage 1. A's
        # 1.5 s dropout begins 0.1 s after B opens input 2.
        a = recording(
            {"a-start": 0, "b-open": 6.2, "b-start": 6.5, "b-tone-on": 11, "b-quit": 15,
             "a-again": 18, "a-stop": 22},
            [(0, 0.5, ()), (0.5, 6.3, (1000,)), (6.3, 7.8, ()), (7.8, 11, (1000,)),
             (11, 11.1, (1000,)), (11.1, 15, (660, 1000)), (15, 16, ()), (16, 22, (1000,))])
        b = recording({"b-start": 0, "b-tone-on": 4.5, "b-quit": 8.5},
                      [(0, 0.3, ()), (0.3, 8.5, (440, 1000))])
        ok, rows, problems = ANALYZER.evaluate({"A": a, "B": b})
        self.assertTrue(ok, ANALYZER.report({"A": a, "B": b}, ok, rows, problems))
        row = next(row for row in rows if row[:2] == ("2 B started", "A"))
        self.assertAlmostEqual(row[3], 1.6)

    def test_marks_between_window_boundaries(self):
        results = scenario()
        # Real marks fall between 50 ms window boundaries.
        for name, offset, stop in (("A", 1234, "a-stop"), ("B", 777, "b-quit")):
            for key in [k for k in results[name] if k.startswith("mark_") and k != f"mark_{stop}"]:
                results[name][key] += offset
        ok, rows, problems = ANALYZER.evaluate(results)
        self.assertTrue(ok, ANALYZER.report(results, ok, rows, problems))
        row = next(row for row in rows if row[:2] == ("5 A only again", "A"))
        self.assertEqual(row[3], 0.0)
        # A failure in a zero-settle stage names a window inside that stage.
        first = ANALYZER.window_range(results["A"], "a-again", "a-stop")[0]
        results["A"][f"w{first}_660"] = 0.006
        ok, rows, _ = ANALYZER.evaluate(results)
        self.assertFalse(ok)
        row = next(row for row in rows if row[:2] == ("5 A only again", "A"))
        self.assertFalse(row[2])
        self.assertIn(f"w{first} (0.00 s): 660 Hz present", row[4])

    def test_stale_peer_audio_after_quit_fails(self):
        results = scenario()
        # B's tone remains in A after the transition into the A-only stage.
        results["A"]["w340_660"] = 0.006
        ok, rows, _ = ANALYZER.evaluate(results)
        self.assertFalse(ok)
        failed = [row for row in rows if not row[2]]
        self.assertEqual([(row[0], row[1]) for row in failed], [("5 A only again", "A")])
        self.assertIn("660 Hz present", failed[0][4])

    def test_slow_recovery_fails(self):
        results = scenario()
        for window in range(260, 320):  # 13.0-16.0 s: never recovers in stage 4
            results["A"][f"w{window}_1000"] = 0.0
        ok, rows, _ = ANALYZER.evaluate(results)
        self.assertFalse(ok)
        self.assertFalse(next(row for row in rows if row[:2] == ("4 B stopped", "A"))[2])

    def test_recovery_beyond_settle_limit_fails(self):
        results = scenario()
        for window in range(180, 192):  # 9.0-9.6 s: tone stage settles only 0.5 s
            results["A"][f"w{window}_660"] = 0.0
        ok, rows, _ = ANALYZER.evaluate(results)
        self.assertFalse(ok)
        row = next(row for row in rows if row[:2] == ("3 A+B playing", "A"))
        self.assertFalse(row[2])

    def test_self_audio_and_short_loss_fail(self):
        for key, value in (("w170_440", 0.006), ("w170_1000", 0.0), ("w50_1000", 0.001)):
            with self.subTest(key=key):
                results = scenario()
                results["A"][key] = value
                self.assertFalse(ANALYZER.evaluate(results)[0])
        results = scenario()
        results["B"]["w140_660"] = 0.006
        self.assertFalse(ANALYZER.evaluate(results)[0])

    def test_missing_microphone_fails(self):
        results = scenario()
        for window in range(400):
            results["A"][f"w{window}_1000"] = 0.0
        self.assertFalse(ANALYZER.evaluate(results)[0])

    def test_invalid_recordings_fail(self):
        for name, key, value in (("A", "status", -1), ("B", "nonfinite", 1),
                                 ("A", "input_timestamp_gaps", 1), ("B", "output_timestamps_missing", 1),
                                 ("B", "rendered_frames", 0), ("A", "w10_1000", float("nan"))):
            with self.subTest(key=key):
                results = scenario()
                results[name][key] = value
                self.assertFalse(ANALYZER.evaluate(results)[0])
        results = scenario()
        del results["A"]["mark_a-again"]
        ok, rows, problems = ANALYZER.evaluate(results)
        self.assertFalse(ok)
        self.assertTrue(any("missing marks a-again" in p for p in problems["A"]))
        results = scenario()
        del results["B"]["w20_440"]
        self.assertFalse(ANALYZER.evaluate(results)[0])
        self.assertFalse(ANALYZER.evaluate({"A": scenario()["A"]})[0])

    def test_discontinuities_are_attributed_to_stages(self):
        results = scenario()
        results["A"]["input_timestamp_gaps"] = 1
        results["A"]["input_gap_at_0"] = 4.2 * RATE  # after b-open, before b-start
        ok, rows, problems = ANALYZER.evaluate(results)
        self.assertFalse(ok)
        self.assertEqual(ANALYZER.gap_stages("A", results["A"], "input_gap_at_"), ["2 B started"])
        self.assertIn("A input timestamp discontinuities: 2 B started",
                      ANALYZER.report(results, ok, rows, problems))


if __name__ == "__main__":
    unittest.main()
