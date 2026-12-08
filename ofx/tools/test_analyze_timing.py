import unittest
from analyze_timing import interval_summary, summarize


class TimingTests(unittest.TestCase):
    def test_overlaps_are_not_double_counted(self):
        self.assertEqual(interval_summary([(0, 10), (2, 4), (8, 15), (20, 25)]),
                         {"occupied_ms": 20, "max_overlapping_callbacks": 2})

    def test_touching_and_zero_length_intervals(self):
        self.assertEqual(interval_summary([(0, 5), (5, 10), (6, 6)]),
                         {"occupied_ms": 10, "max_overlapping_callbacks": 1})

    def test_invalid_intervals(self):
        for interval in ((2, 1), (0, float("nan")), (0, float("inf"))):
            with self.assertRaises(ValueError):
                interval_summary([interval])

    def test_old_log_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "schema-v2"):
            summarize([{"sequence": "1"}])

    def test_runs_and_instances_are_kept_separate(self):
        def row(run, instance, start, end, quality):
            result = dict.fromkeys(("effect_lock_wait_ms", "engine_lock_wait_ms", "fetch_ms",
                                    "input_copy_ms", "open_ms", "engine_ms", "result_copy_ms",
                                    "output_ms", "callback_total_ms"), "0")
            result.update(schema_version="2", run_id=run, instance=instance,
                          start_ms=str(start), end_ms=str(end), quality=quality,
                          interactive="0", draft="0", sequential="1", scale_x="1", scale_y="1")
            return result
        result = summarize([row("a", "1", 0, 10, "full"), row("a", "2", 2, 4, "live"),
                            row("b", "1", 0, 10, "full")])
        self.assertEqual(len(result), 2)
        self.assertEqual(result[0]["max_overlapping_callbacks"], 2)
        self.assertEqual(result[0]["instances"]["1"]["max_overlapping_callbacks"], 1)
        self.assertEqual(result[0]["occupied_ms"], 10)
        self.assertEqual(result[1]["max_overlapping_callbacks"], 1)


if __name__ == "__main__":
    unittest.main()
