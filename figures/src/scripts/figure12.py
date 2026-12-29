"""Figure 12: Graph-DB (LiveGraph) and Embed-Lookup (Qdrant)."""
import matplotlib.pyplot as plt

from common import FONT, RATIOS, bar_panel, crop_together, read_bars, save_page

TITLE = "Overall results of two latency-sensitive workloads"
METRICS = [("qps", "QPS", "QPS"), ("disk_kiops", "Disk IOPS (k)", "IOPS"),
           ("avg_latency_s", "Avg. latency (s)", "avg. latency"),
           ("p99_latency_s", "P99 latency (s)", "P99 latency")]
# workload, name in the captions, bar width, labels of the metrics
WORKLOADS = [("graph-db", "LiveGraph", 0.24, {"qps": "speedup", "avg_latency_s": "percent-last", "p99_latency_s": "percent-last"}),
             ("embed-lookup", "Qdrant", 0.25, {"qps": "speedup", "avg_latency_s": "percent-last", "p99_latency_s": "percent-none"})]


def panels(data):
    figs = []
    for workload, _, width, labels in WORKLOADS:
        for metric, ylabel, _ in METRICS:
            fig = bar_panel(read_bars(data / "figure12.csv", workload, RATIOS, metric), ylabel,
                            labels=labels.get(metric), width=width, disk_limit=metric == "disk_kiops")
            if "latency" in metric:  # center the long titles on the panel
                fig.axes[0].yaxis.label.set_y(0.4)
            figs.append(fig)
    return figs


def draw(data, output):
    plt.rcParams.update(FONT)
    pages = crop_together(panels(data))
    names = [f"{name} {metric}" for _, name, _, _ in WORKLOADS for _, _, metric in METRICS]
    cells = [(f"({'abcdefgh'[i]}) {name}", [page]) for i, (name, page) in enumerate(zip(names, pages))]
    save_page(output, [cells[:4], cells[4:]])
