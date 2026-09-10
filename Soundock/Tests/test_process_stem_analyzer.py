import importlib.util
import math
import tempfile
import unittest
from array import array
from pathlib import Path


SCRIPT = Path(__file__).parents[1] / "Scripts" / "analyze-process-stem-probe.py"
SPEC = importlib.util.spec_from_file_location("process_stem_analyzer", SCRIPT)
assert SPEC is not None and SPEC.loader is not None
ANALYZER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(ANALYZER)


class ProcessStemAnalyzerTests(unittest.TestCase):
    def write_tones(self, path: Path, expected_amplitude: float, rejected_amplitude: float) -> None:
        samples = array("f")
        for index in range(ANALYZER.RATE * 5):
            value = (
                expected_amplitude * math.sin(2 * math.pi * 440 * index / ANALYZER.RATE)
                + rejected_amplitude * math.sin(2 * math.pi * 660 * index / ANALYZER.RATE)
            )
            samples.extend((value, value))
        with path.open("wb") as destination:
            samples.tofile(destination)

    def test_reports_separated_stem(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            recording = Path(directory) / "stem.f32"
            self.write_tones(recording, 0.1, 0.0001)
            expected, rejected = ANALYZER.analyze_recording(recording, 440, 660)
            self.assertGreater(expected, ANALYZER.EXPECTED_MINIMUM)
            self.assertLess(rejected, ANALYZER.REJECTED_MAXIMUM)

    def test_detects_cross_process_tone(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            recording = Path(directory) / "stem.f32"
            self.write_tones(recording, 0.1, 0.02)
            _, rejected = ANALYZER.analyze_recording(recording, 440, 660)
            self.assertGreater(rejected, ANALYZER.REJECTED_MAXIMUM)


if __name__ == "__main__":
    unittest.main()
