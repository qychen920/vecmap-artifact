"""Figure 13: LiveGraph with 22 to 352 client threads, 12.5 % in memory."""
import math

import matplotlib.pyplot as plt
import numpy as np
from matplotlib.transforms import Bbox

from common import COLORS, FONT, HATCHES, INFO, add_legend, largest, read_bars

TITLE = "LiveGraph thread-sensitivity results"
THREADS = ["22", "44", "88", "176", "352"]
WIDTH, HEIGHT = 727.2, 250.8  # points
# The panels of Figure 12 have this scale relative to Figure 13 in the paper.
SCALE = (0.245 * 505.89 / 360) / (0.49 * (505.89 - 24) / 727.2)


def draw(data, output):
    plt.rcParams.update({**FONT, "font.family": "DejaVu Serif", "pdf.fonttype": 42, "hatch.linewidth": 1.0})
    fig = plt.figure(figsize=(WIDTH / 72, HEIGHT / 72))
    x = np.arange(len(THREADS))
    # (metric, label, left edge, smallest upper limit, distance of the ticks)
    for metric, ylabel, left, top, step in (("qps", "QPS", 72, 5.2, 1),
                                            ("avg_latency_s", "Avg. latency (s)", 436.1, 310, 100)):
        ax = fig.add_axes([left / WIDTH, 54 * SCALE / HEIGHT, 280.1 / WIDTH, 114.48 * SCALE / HEIGHT])
        values = read_bars(data / "figure13.csv", "client-threads", THREADS, metric)
        for i, series in enumerate(values):
            ax.bar(x + (i - 1) * 0.25, series, 0.25, color=COLORS[i], hatch=HATCHES[i],
                   edgecolor="black", linewidth=1, zorder=3)
        top = max(top, largest(values) * 1.05)
        step *= math.ceil(top / step / 8)
        ax.set_xlim(-.65, 4.65)
        ax.set_ylim(0, top)
        ax.set_yticks(np.arange(0, top, step))
        ax.set_xticks(x, THREADS)
        ax.tick_params(labelsize=14 * SCALE)
        ax.set_xlabel("# of server threads", fontsize=20 * SCALE, labelpad=4 * SCALE)
        ax.set_ylabel(ylabel, fontsize=20 * SCALE, labelpad=4 * SCALE)
        ax.grid(axis="y", linestyle="--", color="#d9d9d9", linewidth=.6)
        ax.set_axisbelow(True)
    add_legend(fig, .993)
    fig.canvas.draw()
    left = min(ax.get_tightbbox(fig.canvas.get_renderer()).x0 for ax in fig.axes) / fig.dpi
    fig.savefig(output, bbox_inches=Bbox.from_extents(max(0, left - 0.5 / 72), 0, WIDTH / 72, HEIGHT / 72),
                pad_inches=0, facecolor="white", metadata=INFO)
    plt.close(fig)
