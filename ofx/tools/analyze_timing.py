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
        report.update(interval_summary([(float(r["start_ms"]), float(r["end_ms"])) for r in samples]))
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
            origin = min(float(row["start_ms"]) for row in samples)
            for row in samples:
                offset = (float(row["start_ms"]) - origin) / 1000
                windows[int(offset // window_seconds), row["quality"]].append(row)
            report["windows"] = [
                {"offset_seconds": bucket * window_seconds, "quality": quality,
                 "callbacks": len(rows),
                 "cache_hits": sum(row.get("result_cache_hit") == "1" for row in rows),
                 "stages_median_ms": stage_medians(rows)}
                for (bucket, quality), rows in sorted(windows.items())]
        result.append(report)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv_path")
    parser.add_argument("--window-seconds", type=float,
                        help="group callback costs by elapsed-time window and render quality")
    args = parser.parse_args()
    with open(args.csv_path, encoding="utf-8-sig", newline="") as source:
        report = summarize(list(csv.DictReader(source)), args.window_seconds)
    if not report:
        raise ValueError("CSV has no completed callbacks")
    print(json.dumps(report, ensure_ascii=False, indent=2))
    print("Callback occupancy excludes gaps and merges overlaps; it is not T_other or export time.")


if __name__ == "__main__":
    main()
