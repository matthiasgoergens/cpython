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

The figures above were measured on an Apple silicon Mac with Apple clang 17, with the
default `./configure` options (`-O3`, no PGO, no LTO).

## Results on x86-64

The same design on Linux, on an Intel Core i9-13900K with GCC 16.2.1 and GNU
ld 2.47, also with the default `./configure` options (`-O3`, no PGO, no LTO).
30 blocks, seed 3, in `results-o3-layouts-x86-64.jsonl`:

| Workload | Change | 95% interval | A/A control | 95% interval |
|---|---|---|---|---|
| small ints (0 to 19,999) | -2.9% | -8.1% to +2.2% | -1.9% | -7.3% to +3.8% |
| 64-bit ints | +15.6% | +11.7% to +20.1% | +1.7% | -1.2% to +5.8% |
| 128-bit ints | +33.6% | +31.2% to +36.1% | +2.1% | -1.3% to +6.6% |
| 4096-bit ints | +94.4% | +89.2% to +98.9% | +0.1% | -0.9% to +1.2% |
| integral floats | +2.9% | -0.3% to +7.0% | -1.8% | -5.7% to +1.3% |
| random floats in [0, 1) | +35.6% | +30.5% to +41.1% | -2.6% | -5.8% to +0.2% |
| floats with a wide range of exponents | +31.2% | +29.9% to +32.5% | +0.6% | -1.4% to +3.9% |
| strings (control) | +3.9% | +0.6% to +8.6% | +3.0% | +0.1% to +7.7% |

The A/A control is the unpatched build in a second random layout.

The machine was busy with other work, so some runs are far slower than the
rest and the intervals are wider than on the Mac. Such runs are also behind
the figure for strings, whose hash the patch doesn't change: the median over
the blocks is +0.7% there. All runs are in the file and in the table.

This CPU has fast and slow cores. All runs were kept on the fast ones, but
not on one particular core.

On Linux `build.sh` compiles with `-ffunction-sections`, so that `relink.py`
can move single functions. In seven object files that were compared, among
them `pyhash.o` and `longobject.o`, the functions had the same instructions
as in a plain build. Code that GCC marks as cold keeps its usual place.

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
with layout seed k. `relink.py` makes those executables, on macOS and on
Linux.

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
builds/patched/python.exe check.py    # on Linux: builds/patched/python
```

All benchmarks, 30 blocks, and the analysis:

```sh
python3 run.py my-results.jsonl 30
python3 analyse.py my-results.jsonl
```

With random layouts:

```sh
python3 relink.py vanilla-a 0-29 100-129
python3 relink.py patched 0-29
python3 run_layout.py my-layouts.jsonl 30 1 hash_int_1digit,hash_int_64bit,hash_float_integral,hash_float_random,hash_tuple_int_float,dict_int_1digit,dict_float_random,dict_tuple_int_float,set_float_random,set_tuple_int_float,ctl_hash_str,ctl_loop_add,ctl_sort_floats,startup
```

The x86-64 run, on the fast cores (0 to 15 on that CPU):

```sh
taskset --cpu-list 0-15 python3 run_layout.py results-o3-layouts-x86-64.jsonl 30 3 hash_int_1digit,hash_int_64bit,hash_int_128bit,hash_int_4096bit,hash_float_integral,hash_float_random,hash_float_wide_exp,ctl_hash_str
```

`run.py` appends to its results file and skips what is already there, so an
interrupted run can be continued. `spread.py <file> <benchmark>...` lists the
per-process medians of chosen benchmarks. The seeds of the first three
published runs were not recorded, so a rerun uses another random order.
