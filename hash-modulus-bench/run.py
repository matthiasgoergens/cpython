"""Randomised complete block design over CPython builds.

    python run.py <results.jsonl> <blocks> [seed] [bench1,bench2,...]

Block = one pass over all benchmarks, in random order.  Within each
(block, benchmark) cell every build runs once, back to back, in random order.
Appends one JSON line per run, so an interrupted run can be resumed.
"""
import json
import os
import random
import statistics
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
# Where build.sh puts the builds; set HASH_BENCH_BUILDS to use another folder.
BUILDS = os.environ.get("HASH_BENCH_BUILDS", os.path.join(HERE, "builds"))
PYTHON = "python.exe" if sys.platform == "darwin" else "python"
ARMS = {name: os.path.join(BUILDS, name, PYTHON)
        for name in ("vanilla-a", "vanilla-b", "patched")}
WORKER = os.path.join(HERE, "worker.py")
STARTUP_SPAWNS = 15


def clean_env():
    env = {k: v for k, v in os.environ.items() if not k.startswith("PYTHON")}
    return env


def run_worker(exe, bench):
    out = subprocess.run([exe, "-I", WORKER, bench], check=True, capture_output=True,
                         env=clean_env(), text=True).stdout
    return json.loads(out)


def run_startup(exe):
    vals = []
    for _ in range(STARTUP_SPAWNS):
        t0 = time.perf_counter_ns()
        subprocess.run([exe, "-I", "-c", "pass"], check=True, env=clean_env())
        vals.append(time.perf_counter_ns() - t0)
    return vals


def main():
    path, blocks = sys.argv[1], int(sys.argv[2])
    seed = int(sys.argv[3]) if len(sys.argv) > 3 else 1
    rng = random.Random(seed)

    names = json.loads(subprocess.run(
        [ARMS["vanilla-a"], "-I", "-c",
         f"import sys, json; sys.path.insert(0, {HERE!r}); import worker; "
         "print(json.dumps(list(worker.BENCHMARKS)))"],
        check=True, capture_output=True, text=True).stdout)
    names.append("startup")
    if len(sys.argv) > 4:                       # optional: only these benchmarks
        only = set(sys.argv[4].split(","))
        names = [n for n in names if n in only]

    done = set()
    if os.path.exists(path):
        with open(path) as f:
            for line in f:
                r = json.loads(line)
                done.add((r["block"], r["bench"], r["arm"]))

    with open(path, "a") as f:
        for block in range(blocks):
            order = names[:]
            rng.shuffle(order)
            for pos, bench in enumerate(order):
                arms = list(ARMS)
                rng.shuffle(arms)
                for slot, arm in enumerate(arms):
                    if (block, bench, arm) in done:
                        continue
                    vals = run_startup(ARMS[arm]) if bench == "startup" \
                        else run_worker(ARMS[arm], bench)
                    f.write(json.dumps({
                        "block": block, "pos": pos, "slot": slot, "bench": bench,
                        "arm": arm, "median": statistics.median(vals), "values": vals,
                    }) + "\n")
                    f.flush()
            print(f"block {block + 1}/{blocks} done", flush=True)


if __name__ == "__main__":
    main()
