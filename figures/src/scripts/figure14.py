"""Figure 14: Qdrant without a memory limit, cold and warm page cache."""
import matplotlib.pyplot as plt
import numpy as np
from matplotlib.transforms import Bbox

from common import FONT, INFO, read_csv

TITLE = "Impact of adaptive BPF, w. Qdrant QPS timeline"
# (system, policy), label, color, line, marker, marker fill, marker edge, edge width
LINES = [
    (("mmap-fl", "none"), "mmap + FL", "#0072B2", "-.", "s", "#0072B2", "black", 0.55),
    (("vecmap", "always"), "VecMap-fixed", "#777777", "--", "^", "white", "#777777", 1.1),
    (("vecmap", "adaptive"), "VecMap", "#D55E00", "-", "o", "#D55E00", "black", 0.55),
]
# phase, title, end of the time axis, ticks, distance of the time from a line
# that is cut off, position of the time of a line that ends in the panel
PANELS = [
    ("cold", "(a) Cold-start", 40, [0, 10, 20, 30, 40], 90, {"none": (35.2, 805), "adaptive": (20.0, 1040)}),
    ("warm", "(b) Hot-start", 15, [0, 5, 10, 15], 60, {"none": (12.4, 655), "adaptive": (12.4, 1135)}),
]


def draw(data, output):
    plt.rcParams.update({**FONT, "pdf.fonttype": 42})
    seconds = {(row["system"], row["policy"], row["phase"]): float(row["exec_time_s"])
               for row in read_csv(data / "figure14-summary.csv")}
    qps = {}
    for row in read_csv(data / "figure14-timeline.csv"):
        qps.setdefault((row["system"], row["policy"], row["phase"]), []).append(float(row["qps"]))

    fig, axes = plt.subplots(1, 2, figsize=(10.1, 3.55))
    top = max(1300, 1.02 * max(max(series) for series in qps.values()))
    for ax, (phase, title, limit, ticks, above, positions) in zip(axes, PANELS):
        for (system, policy), label, color, line, marker, fill, edge, edge_width in LINES:
            if (system, policy, phase) not in seconds:  # not measured
                continue
            y, total = qps[system, policy, phase], seconds[system, policy, phase]
            ax.plot(range(len(y)), y, color=color, linestyle=line, linewidth=2.2, marker=marker, markersize=5.0,
                    markevery=max(1, len(y) // 8), markerfacecolor=fill, markeredgecolor=edge,
                    markeredgewidth=edge_width, label=label, zorder=3)
            if total > limit:  # cut off: an arrow, and the time next to it
                last = y[min(limit, len(y) - 1)]
                ax.annotate("", xy=(limit, last), xytext=(limit * .93, last),
                            arrowprops=dict(arrowstyle="->", color=color, lw=1.5))
                ax.text(limit - .5, last + above, f"{total:.2f} s", color=color, fontsize=14, ha="right", va="bottom")
            else:
                arrow = dict(arrowstyle="-", color=color, lw=1.1)
                if phase == "cold" and policy == "adaptive":
                    arrow["connectionstyle"] = "angle,angleA=0,angleB=90,rad=0"
                ax.annotate(f"{total:.2f} s", xy=(len(y) - 1, y[-1]),
                            xytext=positions.get(policy, (limit * .6, y[-1] + 200)), fontsize=14, color=color,
                            ha="center", va="center", arrowprops=arrow,
                            bbox=dict(facecolor="white", edgecolor="none", pad=1.2))
        ax.set_xlim(0, limit)
        ax.set_xticks(ticks)
        ax.set_ylim(0, top)
        ax.set_yticks(np.arange(0, top, 250 * max(1, round(top / 1300))))
        ax.set_xlabel("Time (s)", fontsize=18)
        ax.set_ylabel("QPS", fontsize=18)
        ax.set_title(title, fontsize=18, pad=6)
        ax.tick_params(axis="both", labelsize=14)
        ax.grid(axis="y", linestyle="--", linewidth=0.6, alpha=0.3, zorder=0)

    fig.legend(*axes[0].get_legend_handles_labels(), loc="upper center", ncol=3, frameon=True, edgecolor="black",
               fontsize=18, bbox_to_anchor=(0.5, 0.995), columnspacing=1.0, handlelength=2.1, handletextpad=0.5)
    fig.subplots_adjust(left=0.100, right=0.973, bottom=0.20, top=0.70, wspace=0.28)
    fig.canvas.draw()
    left = max(0.0, fig.get_tightbbox(fig.canvas.get_renderer()).x0 - 2 / 72)
    fig.savefig(output, facecolor="white", pad_inches=0, metadata=INFO,
                bbox_inches=Bbox.from_extents(left, 0, fig.get_figwidth(), fig.get_figheight()))
    plt.close(fig)
