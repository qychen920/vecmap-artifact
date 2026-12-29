"""Figure 11: Graph-RW (KnightKing) and M-Interp."""
import matplotlib.pyplot as plt

from common import FONT, RATIOS, bar_panel, crop_together, read_bars, save_page

TITLE = "Overall results of two throughput-oriented workloads"
WORKLOADS = [("graph-rw", "(a) KnightKing results"), ("M-Interp", "(b) M-Interp results")]


def panels(data):
    figs = []
    for workload, _ in WORKLOADS:
        figs.append(bar_panel(read_bars(data / "figure11.csv", workload, RATIOS, "exec_time_s"),
                              "Exec. time (s)", labels="percent-all"))
        figs.append(bar_panel(read_bars(data / "figure11.csv", workload, RATIOS, "disk_kiops"),
                              "Disk IOPS (k)", disk_limit=True))
    return figs


def draw(data, output):
    plt.rcParams.update(FONT)
    pages = crop_together(panels(data))
    save_page(output, [[(caption, pages[2 * i:2 * i + 2]) for i, (_, caption) in enumerate(WORKLOADS)]])
