#!/bin/bash
set -euo pipefail
if [ $# -ne 1 ]; then
    echo "Usage: $0 source-basename" >&2
    exit 2
fi
source "$(dirname -- "$0")/../tools/test-toolchain.sh"
"$cxx" "$1.s" -o "$1" -mcmodel=medany -mabi=lp64d -march=rv64gc -latomic -static
"$objdump" -d "$1" > "$1.txt"
