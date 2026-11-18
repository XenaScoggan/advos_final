#!/usr/bin/env python3
"""Plot stress-ng Bogo ops/s the same way as the GAPBS throughput figure."""

import re
import sys
from pathlib import Path

_OPS = re.compile(r"^\s*bogo-ops:\s*(\d+)\s*$")
_RATE = re.compile(r"^\s*bogo-ops-per-second-real-time:\s*([\d.]+)\s*$")


def _summary(path):
    ops = []
    rates = []
    for line in Path(path).read_text(errors="replace").splitlines():
        found = _OPS.match(line)
        if found:
            ops.append(int(found.group(1)))
            continue
        found = _RATE.match(line)
        if found:
            rates.append(float(found.group(1)))
    if not rates:
        raise SystemExit(f"no bogo ops/s in {path}")
    return rates, {
        "workers": len(rates),
        "bogo_ops": sum(ops),
        "bogo_ops_per_s": round(sum(rates), 2),
    }


def plot(path, dest, label=""):
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    rates, summary = _summary(path)
    ordered = sorted(rates)
    fraction = [(index + 1) / len(ordered) for index in range(len(ordered))]
    mean = sum(rates) / len(rates)

    figure, (numbers, cdf) = plt.subplots(
        1, 2, figsize=(10, 5), gridspec_kw={"width_ratios": [1, 2.2]}
    )
    numbers.axis("off")
    rows = (
        ("Workers", str(summary["workers"])),
        ("Bogo ops", f"{summary['bogo_ops']:g}"),
        ("Bogo ops/s", f"{summary['bogo_ops_per_s']:.2f}"),
    )
    for index, (name, value) in enumerate(rows):
        top = 0.78 - index * 0.28
        numbers.text(
            0.0, top, name, fontsize=11, color="0.35", transform=numbers.transAxes
        )
        numbers.text(0.0, top - 0.12, value, fontsize=16, transform=numbers.transAxes)

    cdf.step(ordered, fraction, where="post")
    cdf.axvline(mean, color="red", linewidth=1.2, label="mean")
    cdf.set_xlabel("bogo ops/s")
    cdf.set_ylabel("fraction of workers")
    cdf.set_ylim(0, 1)
    cdf.legend(loc="lower right")
    cdf.grid(True, alpha=0.3)
    figure.suptitle(f"stress-ng throughput - {label}")
    figure.tight_layout()
    figure.savefig(dest)
    plt.close(figure)


def main():
    if len(sys.argv) not in (3, 4):
        raise SystemExit(
            f"usage: {sys.argv[0]} stress-ng.txt stress-ng_throughput.png [label]"
        )
    label = sys.argv[3] if len(sys.argv) == 4 else ""
    plot(Path(sys.argv[1]), Path(sys.argv[2]), label)


if __name__ == "__main__":
    main()
