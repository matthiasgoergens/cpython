"""One benchmark in one interpreter.  Prints JSON: ns per operation for each repeat.

    python -I worker.py <benchmark> [repeats]

Workloads are generated from a fixed seed, so every build sees the same data.
The hash seed is left random, as in production.
"""
import json
import random
import sys
import time

N = 20_000
rng = random.Random(20261226)


def hash_all(make):
    """Time hash() over N fresh objects."""
    def setup():
        return make()

    def run(data, h=hash):
        for x in data:
            h(x)
    return setup, run, N


def build(make, container):
    def setup():
        return make()

    def run(data):
        container(data)
    return setup, run, N


def ints(lo_bits, hi_bits):
    r = random.Random(1)
    return lambda: [r.getrandbits(hi_bits) | (1 << lo_bits) for _ in range(N)]


def floats_random():
    r = random.Random(2)
    return [r.random() for _ in range(N)]


def floats_wide():
    r = random.Random(3)
    return [r.random() * 10.0 ** r.randint(-300, 300) for _ in range(N)]


def make_fractions():
    from fractions import Fraction
    return [Fraction(i, 7) for i in range(1, N + 1)]


def make_decimals():
    from decimal import Decimal
    return [Decimal(i) / Decimal(8) for i in range(1, N + 1)]


def make_decimals_exp():
    from decimal import Decimal
    return [Decimal(f"{i}e{i % 600 - 300}") for i in range(1, N + 1)]


def make_uuids():
    import uuid
    r = random.Random(4)
    return [uuid.UUID(int=r.getrandbits(128)) for _ in range(N)]


def make_strs():
    return [f"key-{i}-suffix" for i in range(N)]


def ctl_sort():
    r = random.Random(5)
    data = [r.random() for _ in range(N)]
    return (lambda: list(data)), (lambda d: d.sort()), N


def ctl_loop():
    def run(_):
        t = 0
        for i in range(N):
            t += i
        return t
    return (lambda: None), run, N


BENCHMARKS = {
    # int hashing, by width
    "hash_int_1digit": lambda: hash_all(lambda: list(range(N))),
    "hash_int_2digit": lambda: hash_all(ints(40, 59)),
    "hash_int_64bit": lambda: hash_all(ints(63, 64)),
    "hash_int_128bit": lambda: hash_all(ints(127, 128)),
    "hash_int_4096bit": lambda: hash_all(ints(4095, 4096)),
    # float hashing
    "hash_float_integral": lambda: hash_all(lambda: [float(i) for i in range(N)]),
    "hash_float_eighths": lambda: hash_all(lambda: [i / 8 for i in range(1, N + 1)]),
    "hash_float_random": lambda: hash_all(floats_random),
    "hash_float_wide_exp": lambda: hash_all(floats_wide),
    "hash_complex": lambda: hash_all(lambda: [complex(x, -x) for x in floats_random()]),
    # other numeric types and types hashed through int
    "hash_fraction": lambda: hash_all(make_fractions),
    "hash_decimal": lambda: hash_all(make_decimals),
    "hash_decimal_exp": lambda: hash_all(make_decimals_exp),
    "hash_uuid": lambda: hash_all(make_uuids),
    "hash_tuple_int_float": lambda: hash_all(
        lambda: list(zip(range(N), floats_random()))),
    # containers
    "dict_int_1digit": lambda: build(lambda: list(range(N)), dict.fromkeys),
    "set_int_64bit": lambda: build(ints(63, 64), set),
    "set_float_random": lambda: build(floats_random, set),
    "dict_float_integral": lambda: build(lambda: [float(i) for i in range(N)], dict.fromkeys),
    "dict_float_random": lambda: build(floats_random, dict.fromkeys),
    "set_tuple_int_float": lambda: build(lambda: list(zip(range(N), floats_random())), set),
    "dict_tuple_int_float": lambda: build(
        lambda: list(zip(range(N), floats_random())), dict.fromkeys),
    "set_int_128bit": lambda: build(ints(127, 128), set),
    # controls: nothing here touches numeric hashing
    "ctl_hash_str": lambda: hash_all(make_strs),
    "ctl_sort_floats": ctl_sort,
    "ctl_loop_add": ctl_loop,
}


def main():
    name = sys.argv[1]
    repeats = int(sys.argv[2]) if len(sys.argv) > 2 else 7
    setup, run, n_ops = BENCHMARKS[name]()
    timer = time.perf_counter_ns

    # calibrate the inner repetition count once, on a throwaway input
    data = setup()
    t0 = timer(); run(data); dt = timer() - t0
    inner = max(1, min(200, int(30e6 / max(dt, 1))))   # aim for ~30 ms a repeat

    out = []
    for rep in range(repeats + 1):
        datas = [setup() for _ in range(inner)]        # fresh objects: no cached hashes
        t0 = timer()
        for d in datas:
            run(d)
        dt = timer() - t0
        if rep:                                         # first repeat is warm-up
            out.append(dt / (inner * n_ops))
    json.dump(out, sys.stdout)


if __name__ == "__main__":
    main()
