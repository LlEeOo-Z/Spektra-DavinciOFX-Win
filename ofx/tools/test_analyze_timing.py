import unittest
from analyze_timing import (STAGES, attach_memory_samples, compare_full_render, interval_summary, summarize,
                            within_regression_limit)


def export_sample(run, frame, ms=50, **fields):
    row = dict(schema_version="2", run_id=run, time=str(frame), quality="full",
               interactive="0", draft="0", sequential="1", scale_x="1", scale_y="1",
               width="3840", height="2160", engine_width="3840", engine_height="2160",
               result_cache_hit="0", opened_new_session="0", callback_total_ms=str(ms),
               engine_ms=str(ms * 0.8))
    row.update(fields)
    return row


class TimingTests(unittest.TestCase):
    def test_local_times_require_explicit_equal_clip_lengths(self):
        def clips(run, ids):
            return [export_sample(run, t, instance=i) for i in ids for t in (1, 0, 2)]
        a = clips("a", ("14", "62"))
        b = clips("b", ("221", "130"))
        with self.assertRaisesRegex(ValueError, "one full-resolution callback"):
            compare_full_render(a, b)
        report = compare_full_render(a, b, clip_frames=3)
        self.assertEqual(report["matched_warm_callbacks"], 6)
        b[1]["negative_cached"] = "1"
        report = compare_full_render(a, b, clip_frames=3)
        self.assertEqual(report["matched_warm_callbacks"], 5)
        self.assertEqual(report["candidate_excluded"]["negative_reuse"], 1)
        for invalid in [b[:-1], b + [b[1]], [*b[:3], *b[4:], dict(b[3], time="4")]]:
            with self.assertRaises(ValueError):
                compare_full_render(a, invalid, clip_frames=3)

    def test_transport_and_cache_diagnostics(self):
        def row(t, **kwargs):
            fields = dict.fromkeys(STAGES, "1")
            fields.update(kwargs)
            return export_sample("a", t, instance="5", start_ms=str(t), end_ms=str(t+1), **fields)
        rows = [row(0), row(1, transport="cuda-vulkan", negative_cached="1"),
                row(2, transport="cuda-staged", negative_cached="0")]
        result = summarize(rows, 1)[0]
        self.assertEqual(result["transport_counts"], {"unreported": 1, "cuda-vulkan": 1, "cuda-staged": 1})
        self.assertEqual(result["negative_reuse"], 1)
        self.assertEqual(result["windows"][0]["transport_counts"], result["transport_counts"])

    def test_memory_pairs_by_run_and_sequence(self):
        row = export_sample("a", 60, sequence="7", start_ms="100", end_ms="150")
        pool = dict.fromkeys(("vulkan_local_capacity_bytes", "vulkan_local_budget_bytes",
                              "vulkan_local_usage_bytes", "vulkan_local_allocated_bytes",
                              "vulkan_local_limit_bytes", "vulkan_budget_reclaims",
                              "vulkan_driver_budget", "free_bytes"), 0)
        pool.update(vulkan_budget_reclaims=2, vulkan_driver_budget=True)
        records = [dict(run_id=run, sequence=seq, report={"pool": pool})
                   for run, seq in (("b", 7), ("a", 6), ("a", 7))]
        report = [{"run_id": "a"}]
        attach_memory_samples(report, [row], records)
        samples = report[0]["memory_samples"]
        self.assertEqual(len(samples), 1)
        self.assertEqual(samples[0]["offset_seconds"], 0.05)
        self.assertEqual(samples[0]["vulkan_budget_reclaims"], 2)
        self.assertEqual(samples[0]["callback_ms"], 50)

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
        self.assertEqual(result[0]["callback_span_ms"], 10)
        self.assertEqual(result[0]["between_callbacks_ms"], 0)
        self.assertEqual(result[1]["max_overlapping_callbacks"], 1)

    def test_window_medians_separate_full_and_draft_callbacks(self):
        def row(start, quality, ms, hit="0"):
            return dict(dict.fromkeys(STAGES, str(ms)), run_id="a", schema_version="2",
                        instance="one", start_ms=str(start), end_ms=str(start + ms),
                        quality=quality, interactive="0", draft="0", sequential="1",
                        scale_x="1", scale_y="1", result_cache_hit=hit,
                        width="3840", height="2160", engine_width="3840" if quality == "full" else "960",
                        engine_height="2160" if quality == "full" else "540")
        rows = [row(2100, "full", 110), row(100, "full", 50),
                row(100, "live", 12), row(1100, "full", 90, "1")]
        report = summarize(rows, window_seconds=2)[0]
        windows = report["windows"]
        self.assertEqual([(w["offset_seconds"], w["quality"], w["callbacks"],
                           w["cache_hits"], w["stages_median_ms"]["engine_ms"]) for w in windows],
                         [(0, "full", 2, 1, 70), (0, "live", 1, 0, 12), (2, "full", 1, 0, 110)])
        self.assertEqual(windows[0]["callback_p95_ms"], 90)
        self.assertEqual(windows[1]["frame_sizes"], {"3840x2160 -> 960x540": 1})
        self.assertEqual(report["between_callbacks_ms"], 1860)

    def test_comparison_checks_tail_and_excludes_cold_cached_and_draft(self):
        baseline = [export_sample("a", frame) for frame in range(40)]
        candidate = [export_sample("b", frame, 80 if frame < 4 else 50)
                     for frame in reversed(range(40))]
        baseline.append(export_sample("a", 99, 2000, opened_new_session="1"))
        candidate.extend([export_sample("b", 99, 2, result_cache_hit="1"),
                          export_sample("b", 99, 200, quality="live")])
        report = compare_full_render(baseline, candidate)
        self.assertEqual(report["full_resolution_callbacks"], 41)
        self.assertEqual(report["matched_warm_callbacks"], 40)
        self.assertEqual(report["baseline_excluded"]["cold_callbacks"], 1)
        self.assertEqual(report["candidate_excluded"]["cached_callbacks"], 1)
        self.assertEqual(report["candidate_excluded"]["preview_or_scaled_callbacks"], 1)
        self.assertEqual(report["metrics"]["callback_total_ms"]["median"]["change_percent"], 0)
        self.assertAlmostEqual(report["metrics"]["callback_total_ms"]["p95"]["change_percent"], 60)
        self.assertFalse(within_regression_limit(report, 10))
        self.assertTrue(within_regression_limit(report, 60))

    def test_comparison_rejects_different_workloads(self):
        baseline = [export_sample("a", 1), export_sample("a", 2)]
        for changed in (export_sample("b", 3), export_sample("b", 2, draft="1"),
                        export_sample("b", 2, engine_width="960", engine_height="540")):
            with self.assertRaisesRegex(ValueError, "frame times or host render modes differ"):
                compare_full_render(baseline, [export_sample("b", 1), changed])
        with self.assertRaisesRegex(ValueError, "one schema-v2 run"):
            compare_full_render(baseline, [export_sample("b", 1), export_sample("c", 2)])
        with self.assertRaisesRegex(ValueError, "one full-resolution callback per timeline frame"):
            compare_full_render(baseline, [export_sample("b", 1), export_sample("b", 1)])


if __name__ == "__main__":
    unittest.main()
