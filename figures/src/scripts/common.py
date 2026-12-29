"""Shared by the figure scripts: data, bar panels, and the page of a figure."""
import csv
import io
import math
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np
from matplotlib.patches import Patch
from matplotlib.transforms import Bbox
from pypdf import PdfReader, PdfWriter, Transformation

SRC = Path(__file__).resolve().parent.parent
SYSTEMS = ["mmap", "mmap-fl", "vecmap"]
LABELS = ["mmap", "mmap + FL", "VecMap"]
COLORS = ["#fdf0d5", "#a0cbe8", "#4e79a7"]
HATCHES = ["/", "\\", ""]
RATIOS = ["12.5", "25", "50", "75"]
MAX_DISK_IOPS = 3392  # thousands; what the disks of the paper's server can do
FONT = {"font.family": "serif", "axes.linewidth": 1.2, "figure.dpi": 150}
INFO = {"CreationDate": None, "ModDate": None}


def read_csv(path):
    with open(path, newline="") as handle:
        return list(csv.DictReader(handle))


def read_bars(path, workload, points, metric):
    """One array for each system; a missing value is NaN and draws no bar."""
    rows = {row["point"]: row for row in read_csv(path)
            if row["workload"] == workload and row["metric"] == metric}
    return [np.array([float(rows[point][system] or "nan") for point in points]) for system in SYSTEMS]


def largest(values):
    return max((float(v) for array in values for v in array if math.isfinite(v)), default=0.0)


# ---- one bar panel of Figures 11 and 12 -------------------------------------

def label_speedups(ax, x, width, values):
    """Write the ratio to mmap above the bars, without overlaps."""
    items = []
    for positions, series, shift in ((x, values[1], -4), (x + width, values[2], 4)):
        for position, base, value in zip(positions, values[0], series):
            if not (base > 0 and value > 0):  # also false for NaN
                continue
            ratio = value / base
            if ratio < 1:
                text = f"{ratio:.2f}x"
            elif abs(ratio - round(ratio)) < 0.05:
                text = f"{round(ratio)}x"
            else:
                text = f"{ratio:.1f}x"
            items.append(ax.annotate(text, (position, value), xytext=(shift, 2), textcoords="offset points",
                                     ha="center", va="bottom", fontsize=15, fontweight="bold",
                                     color="#333333", zorder=5))
    canvas = ax.figure.canvas

    def boxes():
        canvas.draw()
        return [item.get_window_extent(canvas.get_renderer()) for item in items]

    def overlaps():
        found = boxes()
        return [(i, j) for i in range(len(found)) for j in range(i + 1, len(found)) if found[i].overlaps(found[j])]

    top = ax.get_window_extent(canvas.get_renderer()).y1
    for item, box in zip(items, boxes()):
        if box.y1 >= top - 1:  # no room above: write it to the right of the bar's top
            item.set(ha="left", va="center")
            item.set_position((8, 0))
    for index in {i for pair in overlaps() for i in pair}:
        items[index].set_fontsize(14)
    for _ in range(8):
        pairs = overlaps()
        if not pairs:
            break
        for left, right in pairs:
            if items[left].xy[0] > items[right].xy[0]:
                left, right = right, left
            for index, step in ((left, -2), (right, 2)):
                items[index].set_fontsize(14)
                dx, dy = items[index].get_position()
                items[index].set_position((dx + step, dy))


def label_percentages(ax, x, width, values, keep):
    """Write the percentage of mmap above the bars; keep is "all", "last" or "none"."""
    items = []
    for positions, series in ((x, values[1]), (x + 0.25, values[2])):
        for index, (position, base, value) in enumerate(zip(positions, values[0], series)):
            if base > 0 and value > 0:
                items.append((index, ax.annotate(f"{value / base:.0%}", (position, value), xytext=(0, 3),
                                                 textcoords="offset points", ha="center", va="bottom", rotation=90,
                                                 fontsize=15, fontweight="bold", color="#333333", zorder=5)))
    for _ in range(6 if items else 0):  # make room for the labels
        ax.figure.canvas.draw()
        renderer = ax.figure.canvas.get_renderer()
        box = ax.get_window_extent(renderer)
        overflow = max(item.get_window_extent(renderer).y1 - box.y1 for _, item in items)
        if overflow <= -2:
            break
        low, high = ax.get_ylim()
        ax.set_ylim(low, low + (high - low) * (box.height + overflow + 4) / box.height)
    for index, item in items:
        if keep == "none" or (keep == "last" and index != len(x) - 1):
            item.remove()


def bar_panel(values, ylabel, labels=None, width=0.25, disk_limit=False, title=None):
    """labels: None, "speedup", or "percent-" and all, last or none.

    percent-none only leaves the room for the labels, as in the paper.
    """
    fig, ax = plt.subplots(figsize=(5, 3))
    x = np.arange(len(RATIOS))
    for offset, series, color, hatch in zip((-width, 0, width), values, COLORS, HATCHES):
        ax.bar(x + offset, series, width, color=color, hatch=hatch, edgecolor="black")
    edge = 1.5 * width + 0.05 * (x[-1] + 3 * width)  # also when bars are missing
    ax.set_xlim(-edge, x[-1] + edge)
    ax.set_xlabel("In-mem ratio", fontsize=20)
    ax.set_ylabel(ylabel, fontsize=20)
    if title:
        ax.set_title(title, fontsize=20, pad=6)
    ax.set_xticks(x)
    ax.set_xticklabels([f"{ratio}%" for ratio in RATIOS], fontsize=14)
    ax.tick_params(axis="y", labelsize=14)
    ax.grid(axis="y", linestyle="--", linewidth=0.6, alpha=0.3)
    top = largest(values)
    if disk_limit:
        ax.axhline(y=MAX_DISK_IOPS, color="red", linestyle="-", linewidth=1.5, alpha=0.9)
        ax.text(0.98, MAX_DISK_IOPS, f"Max ({MAX_DISK_IOPS}K)", transform=ax.get_yaxis_transform(),
                color="red", fontsize=12, ha="right", va="bottom")
        top = max(top, MAX_DISK_IOPS)
    ax.set_ylim(0, top * 1.15 if top > 0 else 1)
    fig.subplots_adjust(left=0.20, right=0.98, bottom=0.25, top=0.78)
    if labels == "speedup":
        ax.set_ylim(0, ax.get_ylim()[1] * 1.10)
        label_speedups(ax, x, width, values)
    elif labels:
        label_percentages(ax, x, width, values, labels.removeprefix("percent-"))
    return fig


# ---- the page of a figure ---------------------------------------------------

def add_legend(fig, y, fontsize=20):
    handles = [Patch(facecolor=color, edgecolor="black", hatch=hatch, label=label)
               for color, hatch, label in zip(COLORS, HATCHES, LABELS)]
    legend = fig.legend(handles=handles, loc="upper center", bbox_to_anchor=(.52, y), ncol=3, fontsize=fontsize,
                        frameon=True, edgecolor="black", framealpha=1, handlelength=2.4, handleheight=1,
                        columnspacing=1.8, borderpad=.35, handletextpad=.6)
    legend.get_frame().set_linewidth(1)
    return legend


def as_page(fig, box=None):
    """The figure, or the part inside box (inches), as a PDF page."""
    data = io.BytesIO()
    fig.savefig(data, format="pdf", transparent=True, metadata=INFO,
                **({"bbox_inches": box, "pad_inches": 0} if box else {}))
    plt.close(fig)
    return PdfReader(data).pages[0]


def crop_together(figs):
    """Crop panels to their content, all with the same vertical bounds."""
    boxes = []
    for fig in figs:
        fig.canvas.draw()
        boxes.append(fig.get_tightbbox(fig.canvas.get_renderer()).frozen())
    # Rotated serif labels are larger in the PDF than measured: 10 pt more.
    bottom, top = min(b.y0 for b in boxes) - 2 / 72, max(b.y1 for b in boxes) + 12 / 72
    return [as_page(fig, Bbox.from_extents(b.x0 - 2 / 72, bottom, b.x1 + 2 / 72, top)) for fig, b in zip(figs, boxes)]


def save_page(output, rows, gap=24):
    """Put rows of panels on one page, with the legend above.

    rows: a list of rows; a row is a list of (caption, [pages]).
    """
    caption_height, legend_height = 34, 50
    size = [(sum(float(p.mediabox.width) + gap for _, pages in row for p in pages) - gap,
             max(float(p.mediabox.height) for _, pages in row for p in pages)) for row in rows]
    width = max(w for w, _ in size) + 8
    height = legend_height + sum(h + caption_height for _, h in size)
    text = plt.figure(figsize=(width / 72, height / 72))
    add_legend(text, 1 - 2 / height)
    writer, places, y = PdfWriter(), [], height - legend_height
    for row, (row_width, row_height) in zip(rows, size):
        x, y = (width - row_width) / 2, y - row_height
        for caption, pages in row:
            left = x
            for page in pages:
                places.append((page, x, y))
                x += float(page.mediabox.width) + gap
            text.text((left + x - gap) / 2 / width, (y - 20) / height, caption, fontsize=20, ha="center")
        y -= caption_height
    page = writer.add_blank_page(width=width, height=height)
    page.merge_page(as_page(text))
    for panel, x, y in places:
        page.merge_transformed_page(panel, Transformation().translate(x, y))
    page.compress_content_streams()
    with open(output, "wb") as handle:
        writer.write(handle)
