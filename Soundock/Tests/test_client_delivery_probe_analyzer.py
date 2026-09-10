import array
import importlib.util
import pathlib
import tempfile
import unittest

SCRIPT = pathlib.Path(__file__).parents[1] / "Scripts" / "analyze-client-delivery-probe.py"
SPEC = importlib.util.spec_from_file_location("client_delivery_analyzer", SCRIPT)
ANALYZER = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(ANALYZER)


class ClientDeliveryAnalyzerTests(unittest.TestCase):
    def write(self, directory: pathlib.Path, name: str, left: float, right: float) -> pathlib.Path:
        path = directory / name
        samples = array.array("f", [left, right]) * (3 * ANALYZER.RATE)
        path.write_bytes(samples.tobytes())
        return path

    def test_distinct_stable_signatures_pass(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = pathlib.Path(temporary)
            first = self.write(directory, "a.f32", 0.08, 0.12)
            second = self.write(directory, "b.f32", 0.17, 0.06)
            self.assertTrue(ANALYZER.validate(first, second)[0])

    def test_shared_signature_fails(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = pathlib.Path(temporary)
            first = self.write(directory, "a.f32", 0.08, 0.12)
            second = self.write(directory, "b.f32", 0.08, 0.12)
            self.assertFalse(ANALYZER.validate(first, second)[0])


if __name__ == "__main__":
    unittest.main()
