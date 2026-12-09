import csv
import os
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import matplotlib.ticker

BLUE, ORANGE, AQUA = "#257de0", "#f47230", "#00b894"
TEXT, SOFT, GRID = "#191919", "#666666", "#e6e6e6"


# reads a csv file
def read(name):
    path = "results/" + name
    if not os.path.exists(path):
        return []
    with open(path) as f:
        return list(csv.DictReader(f))


# blank counts as 0
def num(text):
    return float(text) if text else 0.0


# clean axes, light grid
def setup(title, ylabel, log=False):
    fig, ax = plt.subplots(figsize=(7, 4))
    ax.set_title(title, color=TEXT, fontsize=13, loc="left")
    ax.set_ylabel(ylabel, color=SOFT)
    if log:
        ax.set_yscale("log")
    ax.grid(axis="y", color=GRID, linewidth=0.8)
    ax.set_axisbelow(True)
    for side in ["top", "right", "left"]:
        ax.spines[side].set_visible(False)
    ax.spines["bottom"].set_color(SOFT)
    ax.tick_params(colors=SOFT)
    return fig, ax


# number on top of each bar
def label(ax, bars, fmt):
    for b in bars:
        ax.annotate(fmt(b.get_height()), (b.get_x() + b.get_width() / 2, b.get_height()),
                    ha="center", va="bottom", fontsize=9, color=TEXT, xytext=(0, 3), textcoords="offset points")


# bars side by side
def grouped(ax, names, series, fmt):
    width = 0.8 / len(series)
    for i, (title, values, color) in enumerate(series):
        spots = [x + (i - (len(series) - 1) / 2) * width for x in range(len(names))]
        bars = ax.bar(spots, values, width * 0.9, color=color, label=title)
        label(ax, bars, fmt)
    ax.set_xticks(range(len(names)))
    ax.set_xticklabels(names, color=TEXT)
    ax.legend(frameon=False, labelcolor=TEXT, ncol=len(series), loc="upper center", bbox_to_anchor=(0.5, -0.1))


# saves and closes the figure
def save(fig, name):
    fig.tight_layout()
    fig.savefig("results/" + name, dpi=150)
    plt.close(fig)


rows = read("workers.csv")
if rows:
    fig, ax = setup("Messages per second vs worker threads", "messages / sec")
    bars = ax.bar([r["workers"] + (" worker" if r["workers"] == "1" else " workers") for r in rows], [float(r["messages_per_sec"]) for r in rows], 0.5, color=BLUE)
    label(ax, bars, lambda v: f"{v:.0f}")
    save(fig, "workers.png")

    fig, ax = setup("Reply time, 8 clients, 4 workers", "ms")
    four = [r for r in rows if r["workers"] == "4"][0]
    bars = ax.bar(["p50", "p95", "p99"], [float(four[k]) for k in ["p50_ms", "p95_ms", "p99_ms"]], 0.5, color=BLUE)
    label(ax, bars, lambda v: f"{v:.1f} ms")
    save(fig, "percentiles.png")

rows = read("flood.csv")
if rows:
    fig, ax = setup("Scheduler wait by queue, with and without a bot flood", "average wait (ms)")
    grouped(ax, [r["case"] for r in rows],
            [("High queue (chat)", [num(r["high_wait_ms"]) for r in rows], BLUE),
             ("Low queue (bot)", [num(r["low_wait_ms"]) for r in rows], ORANGE)],
            lambda v: f"{v:.2f}")
    save(fig, "flood.png")

rows = read("cache.csv")
if rows:
    fig, ax = setup("Cache hits, misses and evictions", "count")
    grouped(ax, [r["cache"] + " cache" for r in rows],
            [("Hits", [int(r["hits"]) for r in rows], BLUE),
             ("Misses", [int(r["misses"]) for r in rows], ORANGE),
             ("Evictions", [int(r["evictions"]) for r in rows], AQUA)],
            lambda v: f"{v:.0f}")
    save(fig, "cache.png")

for name, title in [("bot.csv", "Bot answer time, mock mode"), ("live_bot.csv", "Bot answer time, live Vertex AI")]:
    rows = read(name)
    if rows:
        new = [float(r["ms"]) for r in rows if r["kind"] == "new"]
        cached = [float(r["ms"]) for r in rows if r["kind"] == "cached"]
        fig, ax = setup(title, "ms (log scale)", log=True)
        grouped(ax, ["Q" + str(i + 1) for i in range(len(new))],
                [("New answer", new, BLUE), ("Same question again (cache)", cached, ORANGE)],
                lambda v: f"{v:.0f}" if v >= 10 else f"{v:.2f}")
        save(fig, name.replace(".csv", ".png"))

rows = read("tls.csv")
if rows:
    names = {"plain": "Plain", "mac": "HMAC", "tls": "TLS", "tls+mac": "TLS + HMAC"}
    fig, ax = setup("TLS and HMAC overhead (100 byte messages)", "messages / sec")
    bars = ax.bar([names[r["way"]] for r in rows], [float(r["messages_per_sec"]) for r in rows], 0.5, color=BLUE)
    label(ax, bars, lambda v: f"{v / 1000:.0f}k")
    ax.yaxis.set_major_formatter(matplotlib.ticker.FuncFormatter(lambda v, _: f"{v / 1000:.0f}k"))
    save(fig, "tls.png")

rows = read("latency.csv")
if rows:
    fig, ax = setup("Local vs network time", "ms (log scale)", log=True)
    bars = ax.bar([r["path"].replace(" (", "\n(") for r in rows], [float(r["ms"]) for r in rows], 0.5, color=BLUE)
    label(ax, bars, lambda v: f"{v:.4f} ms" if v < 0.01 else f"{v:.2f} ms")
    save(fig, "latency.png")

print("done")
