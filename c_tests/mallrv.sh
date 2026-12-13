#!/bin/bash
set -e
script_dir="$(cd -- "$(dirname -- "$0")" && pwd)"
for arg in tcmp t e printint sieve simple tmuldiv tpi ts tarray tbits trw trw2 tmmap tstr \
           tdir fileops ttime tm glob tap tsimplef tphi tf ttt td terrno t_setjmp tex \
           tprintf pis mm tao ttypes nantst sleeptm tatomic lenum tregex trename \
           nqueens ff an ba tgets fopentst targs na termiosf wumpus taux \
           fact hidave mandle mm_old nq1d tfo tld tpopcnt triangle tunwind; do
    echo "$arg"
    pids=()
    for opt in 0 1 2 3 fast; do
        for compiler in gcc clang; do
            "$script_dir/m.sh" "$arg" "$opt" "$compiler" &
            pids+=("$!")
        done
    done
    status=0
    for pid in "${pids[@]}"; do wait "$pid" || status=1; done
    [ "$status" -eq 0 ] || exit "$status"
done
for arg in tins tttu_rv e_rv sieve_rv tfpnan_rv; do
    echo "$arg"
    "$script_dir/ma.sh" "$arg"
done
