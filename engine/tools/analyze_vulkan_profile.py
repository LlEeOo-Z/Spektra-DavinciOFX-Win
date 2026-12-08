"""Summarise optional Vulkan timestamps; CPU wait overlaps GPU execution."""
import argparse
import collections
import csv
import json
import math


def summarize(rows, min_frame=0):
    groups = collections.defaultdict(lambda: collections.defaultdict(float))
    marker_ids = set()
    for row in rows:
        if int(row["frame"]) < min_frame:
            continue
        name = row["kernel"] or row["operation"]
        group = groups[name]
        values = {key: float(row[key]) for key in
                  ("gpu_ms", "record_ms", "submit_ms", "wait_ms", "submit_scope_ms")}
        if any(not math.isfinite(v) or v < 0 for v in values.values()):
            raise ValueError("profile contains invalid durations")
        marker_ids.add((row["engine"], row["frame"]))
        group["records"] += 1
        for key, value in values.items():
            group[key] += value
    return {
        "engine_frame_markers": len(marker_ids),
        "note": "Markers are Gpu.begin_frame calls, not necessarily video frames. GPU and CPU wait overlap; do not add them. Vulkan batch records cover a whole batch; their CPU record window can overlap host-copy records, so those CPU totals are not additive either.",
        "operations": {key: dict(value) for key, value in sorted(
            groups.items(), key=lambda item: item[1]["submit_scope_ms"], reverse=True)},
    }


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv_path")
    parser.add_argument("--min-frame", type=int, default=0,
                        help="Skip initial engine frame markers, e.g. 9 for the matched-control probe")
    args = parser.parse_args()
    with open(args.csv_path, encoding="utf-8-sig", newline="") as source:
        report = summarize(csv.DictReader(source), args.min_frame)
    print(json.dumps(report, ensure_ascii=False, indent=2))
