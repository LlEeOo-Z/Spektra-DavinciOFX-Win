"""Check an isolated, equal-length Fusion sequence and its decoded movie.

Record each job in a JSON file next to the movie. Required keys are 'job'
(GetRenderJobList item), 'status' (GetRenderJobStatus), 'elapsed' (seconds),
'log' (callback CSV path), 'first' and 'last' (1-based data row numbers,
inclusive, measured immediately before and after StartRendering/poll).
"""
import argparse
from fractions import Fraction
import hashlib
import json
import math
from pathlib import Path

from analyze_timing import full_render_samples, read_csv, summarize


def validate_callbacks(rows, frames, clip_frames, width, height):
    """Never search within a log for a favourable timing window."""
    if len(rows) < frames or frames <= 0 or clip_frames <= 0 or frames % clip_frames:
        raise ValueError("missing callbacks or unequal clip lengths")
    samples, excluded, size = full_render_samples(rows[:frames], clip_frames)
    if (size != (width, height) or len(samples) != frames or excluded["cached_callbacks"]
            or excluded["negative_reuse"] or excluded["preview_or_scaled_callbacks"]):
        raise ValueError(f"incomplete or cached export: {size}, {len(samples)}, {excluded}")
    # With the playhead parked outside MarkIn..MarkOut, Resolve may still
    # refresh frame zero after delivery. Count this time in the wall clock.
    if any(r["instance"] != rows[0]["instance"] or float(r["time"]) != 0 or
           r["run_id"] != rows[0]["run_id"] for r in rows[frames:]):
        raise ValueError("unexpected callbacks outside the export")
    report, = summarize(rows[:frames], window_seconds=5)
    report["extra_first_frame_callbacks"] = len(rows) - frames
    return report


def decode(path, frames, width, height, rate):
    import av
    with av.open(str(path)) as movie:
        stream, = movie.streams.video
        stream.thread_type = "AUTO"
        if (stream.width, stream.height) != (width, height) or stream.average_rate != rate:
            raise ValueError("movie size or frame rate mismatch")
        hashes = []
        for i, frame in enumerate(movie.decode(stream)):
            if frame.is_corrupt or frame.pts is None or frame.time_base * frame.pts != i / rate:
                raise ValueError(f"corrupt frame or broken presentation timestamp at {i}")
            pixels = frame.to_ndarray()
            hashes.append(hashlib.sha256(pixels.tobytes()).hexdigest())
        if len(hashes) != frames:
            raise ValueError(f"expected {frames} decoded frames, got {len(hashes)}")
        return dict(codec=stream.codec_context.name, pixel_format=stream.pix_fmt,
                    size=[width, height], rate=str(rate), decoded=len(hashes),
                    distinct_frames=len(set(hashes)), sha256=hashes)


def check(manifest, clip_frames):
    meta = json.loads(manifest.read_text(encoding="utf-8-sig"))
    job, elapsed = meta["job"], float(meta["elapsed"])
    if meta["status"]["JobStatus"] != "Complete" or not math.isfinite(elapsed) or elapsed <= 0:
        raise ValueError("incomplete job or invalid duration")
    frames = job["MarkOut"] - job["MarkIn"] + 1
    w, h = job["FormatWidth"], job["FormatHeight"]
    rate = Fraction(str(job["FrameRate"]))
    if rate in (Fraction("23.976"), Fraction("29.97"), Fraction("59.94")):
        rate = round(rate) * Fraction(1000, 1001)
    rows = read_csv(meta["log"])[meta["first"]-1:meta["last"]]
    if meta["first"] < 1 or len(rows) != meta["last"] - meta["first"] + 1:
        raise ValueError("incorrect log offsets")
    callbacks = validate_callbacks(rows, frames, clip_frames, w, h)
    movie = decode(manifest.with_name(job["OutputFilename"]), frames, w, h, rate)
    return dict(seconds=elapsed, fps=frames/elapsed, callbacks=callbacks, movie=movie)


def compare_movies(reference, movie):
    for key in ("codec", "pixel_format", "size", "rate"):
        if reference[key] != movie[key]:
            raise ValueError(f"movie {key} differs from reference")
    a, b = reference["sha256"], movie["sha256"]
    return sum(x != y for x, y in zip(a, b)) + abs(len(a)-len(b))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("manifests", nargs="+", type=Path)
    ap.add_argument("--clip-frames", type=int, required=True)
    ap.add_argument("--require-equal", action="store_true",
                    help="Fail if any movie differs from the first decoded sequence.")
    args = ap.parse_args()
    if args.require_equal and len({p.resolve() for p in args.manifests}) < 2:
        ap.error("--require-equal needs at least two different job manifests")
    reference = None
    failed = False
    for path in args.manifests:
        result = check(path, args.clip_frames)
        movie = result["movie"]
        description = "reference" if len(args.manifests) > 1 else "no comparison"
        if reference is None:
            reference = movie
        else:
            diff = compare_movies(reference, movie)
            result["different_decoded_frames_vs_first"] = diff
            description = f"differences vs first {diff}"
            failed |= bool(diff)
        out = path.with_suffix(".checked.json")
        out.write_text(json.dumps(result, indent=2), encoding="utf-8")
        print(f"{path.stem} {result['seconds']:.3f} s {result['fps']:.2f} fps, "
              f"decoded {movie['decoded']}, {description}, "
              f"extra first-frame calls {result['callbacks']['extra_first_frame_callbacks']}")
    if args.require_equal and failed:
        raise SystemExit("Decoded sequences differ")


if __name__ == "__main__":
    main()
