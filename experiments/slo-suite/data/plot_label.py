#!/usr/bin/env python3
"""One-line legend for the suite schedulers."""

import sys
from pathlib import Path

LABELS = (
    ("linux", "#1f77b4"),
    ("linux-static", "#ff7f0e"),
    ("dyn-1", "#2ca02c"),
    ("dyn-2", "#d62728"),
)


def plot(dest):
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from matplotlib.patches import Patch

    figure = plt.figure(figsize=(8, 1.1))
    handles = [
        Patch(facecolor=color, edgecolor=color, label=name) for name, color in LABELS
    ]
    legend = figure.legend(
        handles=handles,
        loc="center",
        ncol=len(handles),
        frameon=True,
        fontsize=28,
        handlelength=1.6,
        handleheight=1.1,
        borderpad=0.6,
        labelspacing=0.4,
        columnspacing=1.4,
    )
    figure.canvas.draw()
    box = legend.get_window_extent().transformed(figure.dpi_scale_trans.inverted())
    dest = Path(dest)
    dest.parent.mkdir(parents=True, exist_ok=True)
    figure.savefig(dest, dpi=200, bbox_inches=box.expanded(1.04, 1.2))
    plt.close(figure)
    return dest


def main():
    if len(sys.argv) > 2:
        raise SystemExit(f"usage: {sys.argv[0]} [legend.png]")
    dest = Path(sys.argv[1]) if len(sys.argv) == 2 else Path("legend.png")
    print(plot(dest))


if __name__ == "__main__":
    main()
