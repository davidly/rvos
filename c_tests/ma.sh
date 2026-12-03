#!/bin/bash
set -euo pipefail
if [ $# -ne 1 ]; then
    echo "Usage: $0 source-basename" >&2
    exit 2
fi
source "$(dirname -- "$0")/../tools/test-toolchain.sh"
"$cxx" "$1.s" -o "$1" -mcmodel=medany -mabi=lp64d -march=rv64gc -latomic -static
# Assembly listings (.txt) are off by default; set BUILD_LISTINGS=1 to write them.
if [ "${BUILD_LISTINGS:-0}" = 1 ]; then "$objdump" -d "$1" > "$1.txt"; fi
