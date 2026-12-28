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
make --jobs="$jobs" > make.log 2>&1
./python.exe -c "import sys, decimal, _decimal; print(sys.version); print(sys.hash_info)"
