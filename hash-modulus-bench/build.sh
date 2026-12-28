#!/bin/sh
# Out-of-tree release build of one CPython source tree.
#   build.sh <build-name> <source-dir> [jobs]
# The build goes to builds/<build-name> next to this script, or to
# $HASH_BENCH_BUILDS/<build-name> if that is set.  The source tree must not
# have been configured in place.
set -o errexit
set -o nounset

here=$(cd "$(dirname "$0")" && pwd)
build="${HASH_BENCH_BUILDS:-$here/builds}/$1"
src=$(cd "$2" && pwd)
jobs="${3:-4}"

mkdir -p "$build"
cd "$build"
if [ ! -f Makefile ]; then
    "$src/configure" --quiet > configure.log 2>&1
fi
# relink.py needs every function in a section of its own on Linux; on macOS the
# linker can move functions without that.
extra=""
if [ "$(uname)" = Linux ]; then
    extra="${HASH_BENCH_EXTRA_CFLAGS--ffunction-sections}"
fi
make --jobs="$jobs" EXTRA_CFLAGS="$extra" > make.log 2>&1
if [ -f python.exe ]; then exe=./python.exe; else exe=./python; fi
"$exe" -c "import sys, decimal, _decimal; print(sys.version); print(sys.hash_info)"
