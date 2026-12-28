"""Per-process spread of selected benchmarks, per arm (ns per op, sorted)."""
import json
import sys
from collections import defaultdict

want = sys.argv[2:]
data = defaultdict(list)
with open(sys.argv[1]) as f:
    for line in f:
        r = json.loads(line)
        if r["bench"] in want:
            data[r["bench"], r["arm"]].append(r["median"])
for (bench, arm), vals in sorted(data.items()):
    vals.sort()
    print(f"{bench:22} {arm:10} " + " ".join(f"{v:.0f}" for v in vals))
