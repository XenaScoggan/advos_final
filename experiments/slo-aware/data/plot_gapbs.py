#!/usr/bin/env python3
"""Plot GAPBS trial throughput and the trial-time CDF."""

import sys
from pathlib import Path


def _summary(path):
    times = []
    elapsed = None
    for line in Path(path).read_text(errors="replace").splitlines():
        if line.startswith("# ") and "elapsed_s=" in line:
            for part in line.split():
                if part.startswith("elapsed_s="):
                    elapsed = float(part.split("=", 1)[1])
            continue
        if line.startswith("Trial Time:"):
            times.append(float(line.split()[-1]))
    if not times:
        raise SystemExit(f"no Trial Time lines in {path}")
    mean = sum(times) / len(times)
    if elapsed:
        rate = 0.0 if elapsed <= 0 else len(times) / elapsed
    else:
        rate = 1 / mean
    return times, {
        "trials_logged": len(times),
        "mean_trial_time_s": round(mean, 5),
        "trials_per_second": round(rate, 2),
    }


def plot(path, dest, label=""):
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    times, summary = _summary(path)
    ordered = sorted(times)
    fraction = [(index + 1) / len(ordered) for index in range(len(ordered))]

    figure, (numbers, cdf) = plt.subplots(
        1, 2, figsize=(10, 5), gridspec_kw={"width_ratios": [1, 2.2]}
    )
    numbers.axis("off")
    rows = (
        ("Trials logged", str(summary["trials_logged"])),
        ("Mean trial time", f"{summary['mean_trial_time_s']:.5f} s"),
        ("Trials per second", f"{summary['trials_per_second']:.2f}"),
    )
    for index, (name, value) in enumerate(rows):
        top = 0.78 - index * 0.28
        numbers.text(
            0.0, top, name, fontsize=11, color="0.35", transform=numbers.transAxes
        )
        numbers.text(0.0, top - 0.12, value, fontsize=16, transform=numbers.transAxes)

    cdf.step(ordered, fraction, where="post")
    cdf.axvline(summary["mean_trial_time_s"], color="red", linewidth=1.2, label="mean")
    cdf.set_xlabel("trial time (s)")
    cdf.set_ylabel("fraction of trials")
    cdf.set_ylim(0, 1)
    cdf.legend(loc="lower right")
    cdf.grid(True, alpha=0.3)
    figure.suptitle(f"GAPBS throughput - {label}")
    figure.tight_layout()
    figure.savefig(dest)
    plt.close(figure)


def main():
    if len(sys.argv) not in (3, 4):
        raise SystemExit(f"usage: {sys.argv[0]} gapbs.txt gapbs_throughput.png [label]")
    label = sys.argv[3] if len(sys.argv) == 4 else ""
    plot(Path(sys.argv[1]), Path(sys.argv[2]), label)


if __name__ == "__main__":
    main()
