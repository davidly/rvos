#!/bin/bash
set -e
script_dir="$(cd -- "$(dirname -- "$0")" && pwd)"
for opt in 0 1 2 3 fast; do
    "$script_dir/m.sh" "$1" "$opt"
done
