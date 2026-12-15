#!/bin/bash
if [ "$(uname -s)" = Darwin ]; then
#set -x
set -e
script_dir="$(cd -- "$(dirname -- "$0")" && pwd)"

for arg in sieve e mm ttt;
do
    echo $arg
    for optflag in 0 1 2 3 fast; do
        "$script_dir/m.sh" "$arg" "$optflag"
    done
done

for arg in primes unformatted arrays complexmath recursion int64bits characters fenv;
do
    echo $arg
    for optflag in 0 1 2 3 fast; do
        "$script_dir/mf90.sh" "$arg" "$optflag"
    done
done

    exit $?
fi
script_dir="$(cd -- "$(dirname -- "$0")" && pwd)" || exit 1
exec "${PYTHON:-python3}" "$script_dir/../tools/build-tests.py" fortran --bits 64 "$@"
