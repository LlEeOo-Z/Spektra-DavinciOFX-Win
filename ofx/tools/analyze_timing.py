"""Summarise schema-v2 OFX callback logs without summing overlapping wall time."""
import argparse
import collections
import csv
import json
import math
import statistics


STAGES = ("effect_lock_wait_ms", "engine_lock_wait_ms", "fetch_ms", "input_copy_ms",
          "open_ms", "engine_ms", "result_copy_ms", "output_ms", "callback_total_ms")


def stage_medians(samples):
    return {field: statistics.median(float(row[field]) for row in samples) for field in STAGES}


def transfer_summary(rows):
    return {
        "transport_counts": dict(collections.Counter(row.get("transport") or "unreported" for row in rows)),
        "negative_reuse": sum(row.get("negative_cached") == "1" for row in rows),
    }


def p95(sorted_values):
    return sorted_values[math.ceil(0.95 * len(sorted_values)) - 1]


def interval_summary(intervals):
    events = []
    for start, end in intervals:
        if not math.isfinite(start) or not math.isfinite(end) or end < start:
            raise ValueError("invalid callback interval")
        if end > start:
            events.extend(((start, 1), (end, -1)))
    active = maximum = 0
    covered = 0.0
    previous = None
    # End before start: touching intervals do not overlap.
    for position, delta in sorted(events):
        if active and previous is not None:
            covered += position - previous
        active += delta
        maximum = max(maximum, active)
        previous = position
    return {"occupied_ms": covered, "max_overlapping_callbacks": maximum}


def summarize(rows, window_seconds=None):
    if window_seconds is not None and (not math.isfinite(window_seconds) or window_seconds <= 0):
        raise ValueError("window duration must be positive and finite")
    groups = collections.defaultdict(list)
    for row in rows:
        if row.get("schema_version") != "2" or not row.get("run_id"):
            raise ValueError("requires a fresh schema-v2 CSV (check the .v2.csv sidecar)")
        groups[row["run_id"]].append(row)
    result = []
    for run, samples in groups.items():
        report = {"run_id": run, "callbacks": len(samples)}
        report.update(transfer_summary(samples))
        intervals = [(float(r["start_ms"]), float(r["end_ms"])) for r in samples]
        report.update(interval_summary(intervals))
        origin = min(start for start, _ in intervals)
        span = max(end for _, end in intervals) - origin
        report["callback_span_ms"] = span
        report["between_callbacks_ms"] = max(0, span - report["occupied_ms"])
        report["quality_counts"] = dict(collections.Counter(r["quality"] for r in samples))
        report["host_modes"] = dict(collections.Counter(
            f'interactive={r["interactive"]},draft={r["draft"]},sequential={r["sequential"]}'
            f',quality={r["quality"]},scale={r["scale_x"]}x{r["scale_y"]}' for r in samples))
        report["stages_median_ms"] = stage_medians(samples)
        report["instances"] = {}
        for instance in {r["instance"] for r in samples}:
            subset = [r for r in samples if r["instance"] == instance]
            report["instances"][instance] = interval_summary(
                [(float(r["start_ms"]), float(r["end_ms"])) for r in subset])
        if window_seconds is not None:
            windows = collections.defaultdict(list)
            for row in samples:
                offset = (float(row["start_ms"]) - origin) / 1000
                windows[int(offset // window_seconds), row["quality"]].append(row)
            report["windows"] = [
                {"offset_seconds": bucket * window_seconds, "quality": quality,
                 "callbacks": len(rows),
                 **transfer_summary(rows),
                 "cache_hits": sum(row.get("result_cache_hit") == "1" for row in rows),
                 "callback_p95_ms": p95(sorted(float(r["callback_total_ms"]) for r in rows)),
                 "frame_sizes": dict(collections.Counter(
                     f'{r["width"]}x{r["height"]} -> {r["engine_width"]}x{r["engine_height"]}'
                     for r in rows)),
                 "stages_median_ms": stage_medians(rows)}
                for (bucket, quality), rows in sorted(windows.items())]
        result.append(report)
    return result


def full_render_samples(rows, clip_frames=None):
    # Resolve Fusion uses clip-local times. Only align by clip order when
    # explicitly given the fixed length of a non-overlapping test sequence.
    if clip_frames is not None and (not isinstance(clip_frames, int) or clip_frames <= 0):
        raise ValueError("clip length must be a positive integer")
    runs = {row.get("run_id") for row in rows}
    if len(runs) != 1 or not runs.pop() or any(row.get("schema_version") != "2" for row in rows):
        raise ValueError("comparison requires one schema-v2 run per CSV")
    samples = {}
    clip_ids = {}
    cold = cached = reduced = negative = 0
    for row in rows:
        width, height = int(row["width"]), int(row["height"])
        if (row["quality"] != "full"
                or (width, height) != (int(row["engine_width"]), int(row["engine_height"]))
                or (float(row["scale_x"]), float(row["scale_y"])) != (1.0, 1.0)):
            reduced += 1
            continue
        frame = float(row["time"])
        if clip_frames is not None:
            instance = row.get("instance")
            if not instance or not frame.is_integer() or not 0 <= frame < clip_frames:
                raise ValueError("expected one instance per clip with times starting at zero")
            clip = clip_ids.setdefault(instance, len(clip_ids))
            if clip != len(clip_ids)-1:
                raise ValueError("interleaved clip instances cannot be aligned by order")
            frame += clip * clip_frames
        if not math.isfinite(frame) or frame in samples:
            raise ValueError("comparison requires one full-resolution callback per timeline frame")
        cached += row["result_cache_hit"] == "1"
        negative += row.get("negative_cached") == "1"
        cold += row["opened_new_session"] == "1"
        samples[frame] = row
    if not samples:
        raise ValueError("comparison requires full-resolution callbacks")
    if clip_frames is not None and len(samples) != len(clip_ids) * clip_frames:
        raise ValueError("incomplete local frame sequence")
    dimensions = {(int(row["width"]), int(row["height"])) for row in samples.values()}
    if len(dimensions) != 1:
        raise ValueError("comparison requires a single full-resolution frame size")
    excluded = {"cold_callbacks": cold, "cached_callbacks": cached, "negative_reuse": negative,
                "preview_or_scaled_callbacks": reduced}
    return samples, excluded, dimensions.pop()


def compare_full_render(baseline, candidate, clip_frames=None):
    before, before_counts, before_size = full_render_samples(baseline, clip_frames)
    after, after_counts, after_size = full_render_samples(candidate, clip_frames)

    def workload(samples):
        return {frame: (row["interactive"], row["draft"], row["sequential"])
                for frame, row in samples.items()}

    def measure(rows, field):
        values = sorted(float(row[field]) for row in rows)
        if any(not math.isfinite(value) or value < 0 for value in values):
            raise ValueError(f"invalid timing value in {field}")
        return {"median": statistics.median(values),
                    "p95": p95(values)}

    if before_size != after_size or workload(before) != workload(after):
        raise ValueError("full-resolution frame times or host render modes differ between runs")
    warm_frames = [frame for frame in before if all(row["opened_new_session"] == "0"
                   and row["result_cache_hit"] == "0" and row.get("negative_cached") != "1"
                   for row in (before[frame], after[frame]))]
    if not warm_frames:
        raise ValueError("comparison requires matching warm, uncached callbacks")
    metrics = {}
    for field in ("callback_total_ms", "engine_ms"):
        original = measure((before[frame] for frame in warm_frames), field)
        updated = measure((after[frame] for frame in warm_frames), field)
        metrics[field] = {stat: {"baseline_ms": value, "candidate_ms": updated[stat],
                                 "change_percent": 100 * (updated[stat] - value) / value if value else None}
                          for stat, value in original.items()}
    return {"resolution": before_size, "full_resolution_callbacks": len(before),
            "matched_warm_callbacks": len(warm_frames),
            "baseline_excluded": before_counts, "candidate_excluded": after_counts,
            "baseline_transport": transfer_summary(list(before.values()))["transport_counts"],
            "candidate_transport": transfer_summary(list(after.values()))["transport_counts"],
            "metrics": metrics}


def within_regression_limit(report, limit):
    changes = (metric["change_percent"] for metric in report["metrics"]["callback_total_ms"].values())
    return all(change is not None and change <= limit for change in changes)


def read_csv(path):
    with open(path, encoding="utf-8-sig", newline="") as source:
        return list(csv.DictReader(source))


def attach_memory_samples(report, rows, records):
    by_run = {run["run_id"]: run for run in report}
    origins = {}
    callbacks = {}
    for row in rows:
        run = row["run_id"]
        start = float(row["start_ms"])
        origins[run] = min(start, origins.get(run, start))
        callbacks[run, int(row["sequence"])] = row
    for run in report:
        run["memory_samples"] = []
    for record in records:
        run = record["run_id"]
        row = callbacks.get((run, record["sequence"]))
        if row is None:
            continue
        pool = record["report"]["pool"]
        sample = {"sequence": record["sequence"], "timeline_frame": float(row["time"]),
                  "offset_seconds": (float(row["end_ms"]) - origins[run]) / 1000,
                  "quality": row["quality"], "callback_ms": float(row["callback_total_ms"]),
                  "engine_ms": float(row["engine_ms"]),
                  "idle_pool_bytes": pool["free_bytes"]}
        sample.update({f"vulkan_{key}": pool[f"vulkan_{key}"] for key in (
            "local_capacity_bytes", "local_budget_bytes", "local_usage_bytes", "local_allocated_bytes",
            "local_limit_bytes", "budget_reclaims", "driver_budget")})
        by_run[run]["memory_samples"].append(sample)
    for run in report:
        run["memory_samples"].sort(key=lambda sample: sample["offset_seconds"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv_path")
    parser.add_argument("--window-seconds", type=float,
                        help="group callback costs by elapsed-time window and render quality")
    parser.add_argument("--baseline", metavar="CSV", help="compare matching full-resolution exports")
    parser.add_argument("--clip-frames", type=int, help="align contiguous equal-length clips using local time")
    parser.add_argument("--memory-log", metavar="JSONL", help="attach sampled Vulkan memory to matching callbacks")
    parser.add_argument("--max-regression-percent", type=float,
                        help="fail if median or p95 callback time exceeds this increase")
    args = parser.parse_args()
    limit = args.max_regression_percent
    if args.clip_frames is not None and not args.baseline:
        parser.error("--clip-frames requires --baseline")
    if limit is not None and (not args.baseline or not math.isfinite(limit) or limit < 0):
        parser.error("--max-regression-percent needs --baseline and a finite, nonnegative limit")
    if args.baseline and (args.window_seconds is not None or args.memory_log):
        parser.error("--window-seconds and --memory-log apply to single-log summaries")
    try:
        rows = read_csv(args.csv_path)
        if args.baseline:
            report = compare_full_render(read_csv(args.baseline), rows, args.clip_frames)
            if limit is not None:
                report["max_regression_percent"] = limit
                report["passed"] = within_regression_limit(report, limit)
            print(json.dumps(report, ensure_ascii=False, indent=2))
            return 1 if report.get("passed") is False else 0
        report = summarize(rows, args.window_seconds)
        if args.memory_log:
            with open(args.memory_log, encoding="utf-8-sig") as source:
                attach_memory_samples(report, rows, (json.loads(line) for line in source if line.strip()))
    except (KeyError, ValueError) as error:
        parser.error(str(error))
    if not report:
        raise ValueError("CSV has no completed callbacks")
    print(json.dumps(report, ensure_ascii=False, indent=2))
    print("Callback occupancy excludes gaps and merges overlaps; it is not T_other or export time.")


if __name__ == "__main__":
    raise SystemExit(main())
