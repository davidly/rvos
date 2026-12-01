#!/bin/bash
set -euo pipefail
script_dir="$(cd -- "$(dirname -- "$0")" && pwd)"
for arg in ato e fileops mysort real tap td tphi ttt tmm; do
    echo "$arg"
    for opt in 0 1 2 3; do
        "$script_dir/m.sh" "$arg" "$opt"
    done
done
