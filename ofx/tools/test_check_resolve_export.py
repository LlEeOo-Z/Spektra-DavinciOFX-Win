import unittest
from check_resolve_export import compare_movies, validate_callbacks
from analyze_timing import STAGES


def sample(index, clip, t, **updates):
    row = dict.fromkeys(STAGES, "1")
    row.update(run_id="id", instance=clip, schema_version="2", time=str(t), quality="full",
               width="3840", height="2160", engine_width="3840", engine_height="2160",
               interactive="0", draft="0", sequential="1", scale_x="1", scale_y="1",
               opened_new_session="0", result_cache_hit="0", negative_cached="0",
               start_ms=str(index), end_ms=str(index+1), transport="cuda-vulkan")
    row.update(updates)
    return row


class ExportTests(unittest.TestCase):
    def setUp(self):
        self.rows = [sample(i, name, t) for i, (name, t) in enumerate(
            [("a", 1), ("a", 0), ("a", 2), ("b", 0), ("b", 1), ("b", 2)])]

    def check(self, rows):
        return validate_callbacks(rows, 6, 3, 3840, 2160)

    def test_parked_playhead(self):
        result = self.check(self.rows + [sample(6, "a", 0, negative_cached="1")])
        self.assertEqual(result["extra_first_frame_callbacks"], 1)
        self.assertEqual(result["transport_counts"], {"cuda-vulkan": 6})
        self.assertEqual(result["occupied_ms"], 6)

    def test_reject_unexpected_refresh_or_missing_frame(self):
        for rows in [self.rows[1:], self.rows+[sample(6, "a", 1)],
                     self.rows+[sample(6, "b", 0)], self.rows+[sample(6, "a", 0, run_id="other")],
                     [sample(0, "a", 0)]+self.rows, self.rows[:3]+self.rows[:3]]:
            with self.assertRaises(ValueError):
                self.check(rows)

    def test_reject_scaled_and_cached_callbacks(self):
        for fields in [dict(width="1920"), dict(engine_height="540"), dict(negative_cached="1"),
                       dict(quality="live"), dict(result_cache_hit="1"), dict(scale_x="0.5")]:
            with self.assertRaises(ValueError):
                self.check(self.rows[:5]+[dict(self.rows[5], **fields)])

    def test_compare_decoded_pixels_and_encoding(self):
        movie = dict(codec="hevc", pixel_format="yuv420p", size=[3840, 2160],
                     rate="30000/1001", sha256=["a", "b", "c"])
        self.assertEqual(compare_movies(movie, movie), 0)
        for hashes, expected in [(["a", "B", "c"], 1), (["b", "a", "c"], 2),
                                 (["a", "b"], 1), (["a", "b", "c", "d"], 1)]:
            self.assertEqual(compare_movies(movie, dict(movie, sha256=hashes)), expected)
        for changed in [dict(size=[1920, 1080]), dict(rate="30"), dict(codec="h264"),
                        dict(pixel_format="yuv444p")]:
            with self.assertRaises(ValueError):
                compare_movies(movie, dict(movie, **changed))


if __name__ == "__main__":
    unittest.main()
