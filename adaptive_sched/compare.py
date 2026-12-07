#!/usr/bin/env python3
"""Summarise results/results.csv: before/after table + comparison chart.

usage: python3 compare.py [results/results.csv]
"""
import csv
import os
import sys

path = sys.argv[1] if len(sys.argv) > 1 else "results/results.csv"
outdir = os.path.dirname(path) or "."

lat, hog = {}, {}
with open(path) as f:
    for row in csv.reader(f):
        if not row:
            continue
        if row[0] == "lat":
            # lat,label,n,w_avg,w_p50,w_p95,w_p99,w_max,s_avg,s_p50,s_p95,s_p99
            v = [float(x) for x in row[2:]]
            lat[row[1]] = dict(n=int(v[0]), w_avg=v[1], w_p50=v[2], w_p95=v[3],
                               w_p99=v[4], w_max=v[5], s_avg=v[6], s_p50=v[7],
                               s_p95=v[8], s_p99=v[9])
        elif row[0] == "hog":
            hog[row[1]] = float(row[3])

order = [k for k in ("idle", "baseline", "adaptive") if k in lat]
if "baseline" not in lat or "adaptive" not in lat:
    sys.exit("need both 'baseline' and 'adaptive' rows in " + path)

metrics = [("stall avg", "s_avg"), ("stall p50", "s_p50"), ("stall p95", "s_p95"),
           ("stall p99", "s_p99"), ("wake p95", "w_p95"), ("wake p99", "w_p99"),
           ("wake max", "w_max")]


def pct(before, after):
    return "n/a" if before <= 0 else "%+.0f%%" % ((after - before) / before * 100)


lines = []
hdr = "%-12s" % "metric (us)" + "".join("%12s" % k for k in order) + "%14s" % "change"
lines += [hdr, "-" * len(hdr)]
for name, key in metrics:
    row = "%-12s" % name + "".join("%12.0f" % lat[k][key] for k in order)
    row += "%14s" % pct(lat["baseline"][key], lat["adaptive"][key])
    lines.append(row)
if "baseline" in hog and "adaptive" in hog:
    lines.append("-" * len(hdr))
    lines.append("hog CPU seconds: baseline=%.1f adaptive=%.1f (%s)" % (
        hog["baseline"], hog["adaptive"], pct(hog["baseline"], hog["adaptive"])))
text = "\n".join(lines)
print(text)
with open(os.path.join(outdir, "summary.txt"), "w") as f:
    f.write(text + "\n")

try:
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
except ImportError:
    print("\n(matplotlib not installed: skipped chart. pip install matplotlib)")
    sys.exit(0)

colors = {"idle": "#9c9c9c", "baseline": "#257de0", "adaptive": "#f47230"}
names = {"idle": "No load (reference)", "baseline": "Stock Linux, hogs running",
         "adaptive": "With adaptive_sched"}

fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(11, 4.6), gridspec_kw={"width_ratios": [3, 1.2]})
fig.patch.set_facecolor("#ffffff")

groups = [("avg", "s_avg"), ("p95", "s_p95"), ("p99", "s_p99")]
width = 0.24
for i, k in enumerate(order):
    xs = [g + (i - (len(order) - 1) / 2) * (width + 0.03) for g in range(len(groups))]
    vals = [lat[k][key] / 1000.0 for _, key in groups]
    ax1.bar(xs, vals, width, color=colors[k], label=names[k])
    for x, v in zip(xs, vals):
        ax1.text(x, v, "%.1f" % v, ha="center", va="bottom", fontsize=8, color="#666666")
ax1.set_xticks(range(len(groups)))
ax1.set_xticklabels([g for g, _ in groups])
ax1.set_ylabel("extra delay for the interactive task (ms)")
ax1.set_title("Interactive task: time lost waiting behind other tasks\n(lower is better)",
              fontsize=11, loc="left")
ax1.legend(frameon=False, fontsize=9)

hk = [k for k in ("baseline", "adaptive") if k in hog]
ax2.bar(range(len(hk)), [hog[k] for k in hk], 0.5, color=[colors[k] for k in hk])
for i, k in enumerate(hk):
    ax2.text(i, hog[k], "%.1f" % hog[k], ha="center", va="bottom", fontsize=8, color="#666666")
ax2.set_xticks(range(len(hk)))
ax2.set_xticklabels(["Stock", "adaptive_sched"][: len(hk)])
ax2.set_ylabel("CPU seconds used by the hogs")
ax2.set_title("Hogs are not starved\n(similar is good)", fontsize=11, loc="left")

for ax in (ax1, ax2):
    ax.set_facecolor("#ffffff")
    for s in ("top", "right"):
        ax.spines[s].set_visible(False)
    for s in ("left", "bottom"):
        ax.spines[s].set_color("#bbbbbb")
    ax.tick_params(colors="#666666")
    ax.yaxis.grid(True, color="#eeeeee")
    ax.set_axisbelow(True)

fig.tight_layout()
png = os.path.join(outdir, "comparison.png")
fig.savefig(png, dpi=160)
print("\nchart written to", png)
