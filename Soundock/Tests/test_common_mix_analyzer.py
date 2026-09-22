import array
import importlib.util
import math
import pathlib
import tempfile
import unittest

SCRIPT = pathlib.Path(__file__).parents[1] / "Scripts" / "analyze-common-mix-fixture.py"
SPEC = importlib.util.spec_from_file_location("common_mix_analyzer", SCRIPT)
ANALYZER = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(ANALYZER)


class CommonMixAnalyzerTests(unittest.TestCase):
    def write(self, directory: pathlib.Path, name: str, frequencies: list[float]) -> pathlib.Path:
        frames = 5 * ANALYZER.RATE
        mono = [
            sum(0.02 * math.sin(2 * math.pi * frequency * index / ANALYZER.RATE)
                for frequency in frequencies)
            for index in range(frames)
        ]
        stereo = array.array("f", (sample for value in mono for sample in (value, value)))
        path = directory / name
        path.write_bytes(stereo.tobytes())
        return path

    def test_all_expected_tones_pass(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = self.write(pathlib.Path(temporary), "both.f32", [440.0, 660.0])
            self.assertTrue(ANALYZER.validate_recording(path, [440.0, 660.0])[0])

    def test_missing_tone_fails(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = self.write(pathlib.Path(temporary), "one.f32", [440.0])
            self.assertFalse(ANALYZER.validate_recording(path, [440.0, 660.0])[0])


if __name__ == "__main__":
    unittest.main()
