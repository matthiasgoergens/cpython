"""Paired analysis of run.py output.

    python analyse.py <results.jsonl>

For each benchmark and block, d = log(time[arm] / time[vanilla-a]).  Reports the
geometric-mean ratio, a 95% bootstrap interval over blocks, and a sign-flip
randomisation p-value (Holm-adjusted across benchmarks).  vanilla-b is an A/A
control: the same source built a second time.
"""
import json
import math
import random
import statistics
import sys
from collections import defaultdict

BASE = "vanilla-a"
rng = random.Random(7)


def paired(cells, arm):
    return [math.log(c[arm] / c[BASE]) for c in cells.values() if arm in c and BASE in c]


def boot_ci(d, reps=10_000):
    n = len(d)
    means = sorted(statistics.fmean(rng.choices(d, k=n)) for _ in range(reps))
    return means[int(0.025 * reps)], means[int(0.975 * reps) - 1]


def signflip_p(d, reps=20_000):
    obs = abs(statistics.fmean(d))
    hits = sum(abs(statistics.fmean(x if rng.random() < 0.5 else -x for x in d)) >= obs
               for _ in range(reps))
    return (hits + 1) / (reps + 1)


def holm(ps):
    order = sorted(range(len(ps)), key=lambda i: ps[i])
    adj, running = [0.0] * len(ps), 0.0
    for rank, i in enumerate(order):
        running = max(running, min(1.0, ps[i] * (len(ps) - rank)))
        adj[i] = running
    return adj


def main():
    data = defaultdict(lambda: defaultdict(dict))
    with open(sys.argv[1]) as f:
        for line in f:
            r = json.loads(line)
            data[r["bench"]][r["block"]][r["arm"]] = r["median"]

    rows = []
    for bench in sorted(data):
        cells = data[bench]
        base = statistics.median(c[BASE] for c in cells.values() if BASE in c)
        row = {"bench": bench, "base_ns": base, "blocks": len(cells)}
        for arm in ("patched", "vanilla-b"):
            d = paired(cells, arm)
            lo, hi = boot_ci(d)
            row[arm] = (math.exp(statistics.fmean(d)), math.exp(lo), math.exp(hi), signflip_p(d))
        rows.append(row)

    for arm in ("patched", "vanilla-b"):
        adj = holm([r[arm][3] for r in rows])
        for r, a in zip(rows, adj):
            r[arm] += (a,)

    def pct(x):
        return f"{(x - 1) * 100:+.1f}%"

    unit = lambda r: (r["base_ns"] / 1e6, "ms") if r["bench"] == "startup" else (r["base_ns"], "ns")
    print(f"blocks per benchmark: {rows[0]['blocks']}; baseline = {BASE}; "
          "ratio > 1 means slower than baseline")
    print(f"{'benchmark':24}{'baseline':>12}  {'patched':>8} {'95% CI':>18} {'p(Holm)':>8}"
          f"  | {'A/A ctl':>8} {'95% CI':>18} {'p(Holm)':>8}")
    for r in rows:
        v, u = unit(r)
        p, c = r["patched"], r["vanilla-b"]
        print(f"{r['bench']:24}{v:>9.2f} {u:2}  {pct(p[0]):>8} "
              f"{'[' + pct(p[1]) + ', ' + pct(p[2]) + ']':>18} {p[4]:>8.4f}"
              f"  | {pct(c[0]):>8} {'[' + pct(c[1]) + ', ' + pct(c[2]) + ']':>18} {c[4]:>8.4f}")


if __name__ == "__main__":
    main()
