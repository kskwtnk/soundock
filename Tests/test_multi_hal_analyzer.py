import importlib.util
import pathlib
import unittest


SCRIPT = pathlib.Path(__file__).parents[1] / "Scripts" / "analyze-multi-hal-probe.py"
SPEC = importlib.util.spec_from_file_location("multi_hal_analyzer", SCRIPT)
ANALYZER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(ANALYZER)


def result(*tones):
    values = {"status": 0, "frames": 480000, "nonfinite": 0, "rms": 0.01}
    for window in range(24):
        for tone in (440, 660, 880):
            values[f"w{window}_{tone}"] = 0.01 if tone in tones else 0.0
            values[f"w{window}_{tone}_short"] = 0.01 if tone in tones else 0.0
    return values


class MultiHALAnalyzerTests(unittest.TestCase):
    def test_expected_routes(self):
        for mode, results in (
            ("cross", [result(660), result(440)]),
            ("third", [result(660), result(440)]),
            ("shared", [result(880), result(880), result(440, 660)]),
            ("triple", [result(660, 880), result(440, 880), result(440, 660)]),
            ("scope-limited", [result(660), result(440), {"status": 0, "rendered_frames": 480000}]),
            ("scope-all", [result(660, 880), result(440, 880), {"status": 0, "rendered_frames": 480000}]),
            ("mic", [result(), result()]),
        ):
            with self.subTest(mode=mode):
                self.assertTrue(ANALYZER.evaluate(mode, results)[0])

    def test_intermittent_loss_and_self_audio_fail(self):
        for value in (0.0, 0.01):
            with self.subTest(value=value):
                a, b = result(660), result(440)
                key = "w2_660_short" if value == 0.0 else "w2_440_short"
                a[key] = value
                ok, windows = ANALYZER.evaluate("cross", [a, b])
                self.assertFalse(ok)
                self.assertEqual(windows, [True, True, False] + [True] * 21)

    def test_incomplete_nonfinite_or_failed_results_fail(self):
        for key, value in (("frames", 100), ("nonfinite", 1),
                           ("status", -1), ("w0_660_short", float("nan"))):
            with self.subTest(key=key):
                a, b = result(660), result(440)
                a[key] = value
                self.assertFalse(ANALYZER.evaluate("cross", [a, b])[0])

    def test_missing_window_fails(self):
        a, b = result(660), result(440)
        del a["w23_660_short"]
        self.assertFalse(ANALYZER.evaluate("cross", [a, b])[0])

    def test_phase_cancellation_does_not_hide_a_present_tone(self):
        a, b = result(660), result(440)
        a["w2_660"] = 0.0  # Coherent 250 ms sum cancels across phase changes.
        self.assertTrue(ANALYZER.evaluate("cross", [a, b])[0])
        a["w2_440_short"] = 0.001  # The excluded source must still be rejected.
        self.assertFalse(ANALYZER.evaluate("cross", [a, b])[0])

    def test_scope_requires_correct_extra_source_and_successful_output(self):
        a, b, output = result(660), result(440), {"status": 0, "rendered_frames": 480000}
        self.assertFalse(ANALYZER.evaluate("scope-all", [a, b, output])[0])
        a, b = result(660, 880), result(440, 880)
        self.assertFalse(ANALYZER.evaluate("scope-limited", [a, b, output])[0])
        self.assertFalse(ANALYZER.evaluate("scope-all", [a, b, {"status": -1}])[0])
        self.assertFalse(ANALYZER.evaluate("scope-all", [a, b, {"status": 0}])[0])


if __name__ == "__main__":
    unittest.main()
