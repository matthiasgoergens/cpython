# Benchmarks for the secret hash modulus prototype

The commit below this one is a prototype: numeric hashes are reduced modulo a
per-process prime P with 2**60 <= P < 2**61, derived from the hash secret,
instead of the fixed 2**61 - 1. This folder has what is needed to measure
what that costs, and the raw results behind the figures quoted in
python/cpython issue 164723.

It is a prototype for measuring, not a proposal to merge as it is.

## Results

Change in the time of `hash()` on fresh objects, patched against unpatched,
geometric mean over 30 blocks:

| Workload | Change | 95% interval | File |
|---|---|---|---|
| small ints (0 to 19,999) | +0.7% | -1.1% to +2.7% | `results-o3-layouts.jsonl` |
| 64-bit ints | +17.2% | +15.0% to +19.2% | `results-o3-layouts.jsonl` |
| 128-bit ints | +24.4% | +22.2% to +26.5% | `results-o3-layouts-wide.jsonl` |
| 4096-bit ints | +77.0% | +75.8% to +78.2% | `results-o3-layouts-wide.jsonl` |
| integral floats | +1.5% | +0.5% to +2.5% | `results-o3-layouts.jsonl` |
| random floats in [0, 1) | +43.2% | +39.8% to +46.7% | `results-o3-layouts.jsonl` |
| floats with a wide range of exponents | +49.8% | +46.3% to +53.2% | `results-o3-layouts-wide.jsonl` |

All seven come from the same design: a new random code layout for every
block, as described below.

`python3 analyse.py <file>` prints these and the other benchmarks in each
file, among them containers, tuples, `Fraction`, `Decimal` and three controls
that do not hash numbers.

The four files:

- `results-o3-layouts.jsonl` and `results-o3-layouts-wide.jsonl`: subsets of
  the benchmarks, with the interpreter relinked in a new random code layout
  for every block, so that the difference is averaged over layouts. The
  second file was measured later, with seed 2, to have the three remaining
  figures of the table on this design too.
- `results-o3.jsonl`: all hash benchmarks, with one fixed layout per build.
- `results-o3-containers.jsonl`: further container benchmarks, also with one
  fixed layout per build.

The fixed-layout figures differ somewhat: there the same benchmarks gave +22.2%
for 64-bit ints, +25.0% for 128-bit ints, +70.4% for 4096-bit ints, +46.8%
for random floats and +50.4% for floats with a wide range of exponents.

They were measured on an Apple silicon Mac with Apple clang 17, with the
default `./configure` options (`-O3`, no PGO, no LTO).

## Design

`run.py` runs a randomised complete block design. A block is one pass over
all benchmarks in random order; within each benchmark every build runs once,
back to back, in random order. Each run is a new process with a random hash
seed. `worker.py` holds the workloads.

There are three arms: `vanilla-a` and `vanilla-b` are two builds of the same
unpatched source, so their difference shows the noise, and `patched` is this
branch. `analyse.py` compares each arm with `vanilla-a` within a block, and
reports the geometric mean ratio, a bootstrap interval over blocks, and a
sign-flip randomisation p-value with Holm's correction.

In `run_layout.py` the arms of block k are the unpatched build with layout
seed k, the unpatched build with layout seed 100 + k, and the patched build
with layout seed k. `relink.py` makes those executables. It is for macOS
only.

## Running it

The unpatched base is commit `571fa87af0afe84df9719bc8ef54fa5a3a7dcd8c` of
python/cpython. From the root of this checkout:

```sh
git worktree add ../vanilla 571fa87af0afe84df9719bc8ef54fa5a3a7dcd8c
cd hash-modulus-bench
sh build.sh vanilla-a ../../vanilla
sh build.sh vanilla-b ../../vanilla
sh build.sh patched ..
```

The builds go to `builds/` in this folder; set `HASH_BENCH_BUILDS` to put
them elsewhere. Neither source tree may have been configured in place.

Check that the patched build keeps the documented relations between the
hashes of `int`, `float`, `Fraction`, `Decimal` and `complex`:

```sh
builds/patched/python.exe check.py
```

All benchmarks, 30 blocks, and the analysis:

```sh
python3 run.py my-results.jsonl 30
python3 analyse.py my-results.jsonl
```

With random layouts (macOS):

```sh
python3 relink.py vanilla-a 0-29 100-129
python3 relink.py patched 0-29
python3 run_layout.py my-layouts.jsonl 30 1 hash_int_1digit,hash_int_64bit,hash_float_integral,hash_float_random,hash_tuple_int_float,dict_int_1digit,dict_float_random,dict_tuple_int_float,set_float_random,set_tuple_int_float,ctl_hash_str,ctl_loop_add,ctl_sort_floats,startup
```

`run.py` appends to its results file and skips what is already there, so an
interrupted run can be continued. `spread.py <file> <benchmark>...` lists the
per-process medians of chosen benchmarks. The seeds of the first three
published runs were not recorded, so a rerun uses another random order.
