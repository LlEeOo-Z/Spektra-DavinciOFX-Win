"""Numeric checks for the independent DWG/Intermediate reference."""
import unittest

try:
    import numpy as np
except ImportError:
    np = None
else:
    import grading_check as gc


@unittest.skipIf(np is None, "requires NumPy")
class GradingCheck(unittest.TestCase):
    def test_published_values(self):
        linear = [-0.01, 0, 0.18, 1, 10, 40, 100]
        encoded = [-0.104443, 0, 0.336043, 0.513837, 0.756599, 0.903125, 1]
        np.testing.assert_allclose(gc.to_di(linear), encoded, atol=6e-7, rtol=0)

    def test_extended_range(self):
        x = np.array([[-0.02, 0.18, 1.5], [2, 0.0, 0.02], [100, 100, 100]])
        np.testing.assert_allclose(gc.decode(gc.encode(x)), x, atol=2e-7, rtol=1e-7)

    def test_exposure_fixture(self):
        frames = dict(gc.charts())
        for name in ("dark", "bright", "grey"):
            np.testing.assert_equal(frames[name][270, 480], 0.18)
        self.assertGreater(frames["bright"][0, 0, 0], frames["dark"][0, 0, 0])


if __name__ == "__main__":
    unittest.main()
