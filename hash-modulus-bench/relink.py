"""Relink a built interpreter with a random code layout.

    python relink.py <build-name> <seed> [<seed> ...]

macOS only: it uses the Apple linker's -order_file and macOS nm options.
For each seed, writes builds/<build-name>/python-lay-<seed>.exe, linked from the
same object files as python.exe but with
  * the object files given to the linker in a random order, and
  * every function placed in a random order via the linker's -order_file.
Only the main executable is relinked; extension modules are left alone.
"""
import os
import random
import re
import shlex
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
# Where build.sh puts the builds; set HASH_BENCH_BUILDS to use another folder.
BUILDS = os.environ.get("HASH_BENCH_BUILDS", os.path.join(HERE, "builds"))


def link_command(build):
    with open(os.path.join(build, "make.log")) as f:
        lines = [l for l in f if " -o python.exe " in l]
    assert len(lines) == 1, len(lines)
    return shlex.split(lines[0])


def text_symbols(build, objects):
    """[(object, symbol)] for every function defined in the given object files."""
    out = []
    for obj in objects:
        res = subprocess.run(["nm", "-U", "-j", "-s", "__TEXT", "__text", obj],
                             cwd=build, capture_output=True, text=True, check=True)
        for sym in res.stdout.split():
            if sym.startswith("_") and not sym.startswith("__mh"):
                out.append((obj, sym))
    return out


def relink(build_name, seed):
    build = os.path.join(BUILDS, build_name)
    cmd = link_command(build)
    objects = [a for a in cmd if a.endswith(".o")]
    rest = [a for a in cmd if not a.endswith(".o")]
    rng = random.Random(f"{build_name}/{seed}")

    shuffled = objects[:]
    rng.shuffle(shuffled)
    syms = text_symbols(build, objects)
    rng.shuffle(syms)
    order_path = os.path.join(build, f"layout-{seed}.order")
    with open(order_path, "w") as f:
        for obj, sym in syms:
            f.write(f"{os.path.basename(obj)}:{sym}\n")

    exe = f"python-lay-{seed}.exe"
    i = rest.index("-o")
    rest[i + 1] = exe
    # keep the compiler driver and its leading flags first, then objects, then libs
    head, tail = rest[:i + 2], rest[i + 2:]
    full = head + shuffled + tail + [f"-Wl,-order_file,{order_path}"]
    res = subprocess.run(full, cwd=build, capture_output=True, text=True)
    if res.returncode != 0:
        sys.exit(f"link failed for {build_name}/{seed}:\n{res.stderr[-2000:]}")
    warn = [l for l in res.stderr.splitlines() if l.strip()]
    return os.path.join(build, exe), len(syms), len(warn)


def addresses(exe, names):
    res = subprocess.run(["nm", "-n", exe], capture_output=True, text=True, check=True)
    found = {}
    for line in res.stdout.splitlines():
        m = re.match(r"([0-9a-f]+) [tT] (\S+)$", line)
        if m and m.group(2) in names:
            found[m.group(2)] = int(m.group(1), 16)
    return found


if __name__ == "__main__":
    build_name = sys.argv[1]
    probe = ["_long_hash", "__Py_HashDouble", "_tuple_hash", "__PyEval_EvalFrameDefault",
             "_PyObject_Hash", "__PyObject_Malloc"]
    seeds = []
    for arg in sys.argv[2:]:                    # "0-29" expands to a range
        m = re.fullmatch(r"(\d+)-(\d+)", arg)
        seeds += [str(i) for i in range(int(m[1]), int(m[2]) + 1)] if m else [arg]
    for seed in seeds:
        exe, nsyms, nwarn = relink(build_name, seed)
        addr = addresses(exe, probe)
        base = min(addr.values())
        ver = subprocess.run([exe, "-I", "-c", "import sys, math; print(sys.hash_info.modulus > 0)"],
                             capture_output=True, text=True).stdout.strip()
        print(f"{build_name} seed {seed}: {nsyms} functions ordered, {nwarn} linker warnings, "
              f"runs={ver}, offsets(KiB) " +
              " ".join(f"{n.lstrip('_')}={(a - base) // 1024}" for n, a in sorted(addr.items())),
              flush=True)
