"""Randomised block design in which every block also uses fresh random code layouts.

    python run_layout.py <results.jsonl> <blocks> <seed> <bench1,bench2,...>

In block k the three arms are
    vanilla-a : vanilla,  layout seed k
    vanilla-b : vanilla,  layout seed 100+k   (same code, different layout)
    patched   : patched,  layout seed k
so differences between arms are averaged over layouts, and vanilla-b against
vanilla-a measures what layout alone does.  Executables come from relink.py.
"""
import json
import os
import random
import statistics
import sys

import run

BUILDS = run.BUILDS


def arms_for(block):
    return {
        "vanilla-a": os.path.join(BUILDS, "vanilla-a", f"python-lay-{block}.exe"),
        "vanilla-b": os.path.join(BUILDS, "vanilla-a", f"python-lay-{100 + block}.exe"),
        "patched": os.path.join(BUILDS, "patched", f"python-lay-{block}.exe"),
    }


def main():
    path, blocks, seed = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
    names = sys.argv[4].split(",")
    rng = random.Random(seed)
    for b in range(blocks):
        for exe in arms_for(b).values():
            assert os.path.exists(exe), exe

    with open(path, "a") as f:
        for block in range(blocks):
            arms_map = arms_for(block)
            order = names[:]
            rng.shuffle(order)
            for pos, bench in enumerate(order):
                arms = list(arms_map)
                rng.shuffle(arms)
                for slot, arm in enumerate(arms):
                    vals = run.run_startup(arms_map[arm]) if bench == "startup" \
                        else run.run_worker(arms_map[arm], bench)
                    f.write(json.dumps({
                        "block": block, "pos": pos, "slot": slot, "bench": bench, "arm": arm,
                        "median": statistics.median(vals), "values": vals,
                    }) + "\n")
                    f.flush()
            print(f"block {block + 1}/{blocks} done", flush=True)


if __name__ == "__main__":
    main()
