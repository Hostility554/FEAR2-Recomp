"""Summarize Switch 2 frame windows and isolate measured render-thread logging.

Select a known gameplay range with --first and --last. Use only the main log
for a run, since manual captures contain overlapping copies of the same log.
"""
import argparse
from pathlib import Path
import re

WINDOW = re.compile(
    r"perf: frame=(\d+) fps=[\d.]+ ms avg=([\d.]+) .*?"
    r"over33=(\d+)/(\d+) .*?window-ms\(log/io/wait\)=([\d.]+)/"
)


def summarize(lines, first=1, last=None):
    frames = late = windows = 0
    elapsed = logging = peak = 0.0
    for line in lines:
        match = WINDOW.search(line)
        if not match:
            continue
        end, avg, missed, n, log_ms = match.groups()
        end, n = int(end), int(n)
        if end - n + 1 < first or (last is not None and end > last):
            continue
        frames += n
        late += int(missed)
        windows += 1
        # avg is per frame. StallTimer reports totals for the entire window.
        elapsed += float(avg) * n
        logging += float(log_ms)
        peak = max(peak, float(log_ms))
    if not frames or elapsed <= logging:
        raise ValueError("No usable complete frame windows in the requested range")
    fps = 1000 * frames / elapsed
    # Optimistic calculation only. GPU waits may absorb any time saved.
    gain = fps * logging / (elapsed - logging)
    return (f"{windows} windows, {frames} submitted frames, {fps:.2f} FPS, "
            f"{late/frames:.1%} over 33.33 ms\n"
            f"Render-thread logging averaged {logging/frames:.4f} ms/frame "
            f"(worst window total {peak:.2f} ms).\n"
            f"Recovering all measured log time alone would add {gain:.4f} FPS. "
            "This excludes instrumentation overhead and other threads.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--first", type=int, default=1)
    parser.add_argument("--last", type=int)
    args = parser.parse_args()
    try:
        with args.log.open(encoding="utf-8", errors="replace") as log:
            print(summarize(log, args.first, args.last))
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
