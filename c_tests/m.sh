#!/bin/bash
set -euo pipefail
if [ $# -lt 1 ]; then
    echo "Usage: $0 source-basename [0|1|2|3|fast]" >&2
    exit 2
fi
opt=${2:-2}
case "$opt" in 0|1|2|3|fast) ;; *) echo "Invalid optimization level: $opt" >&2; exit 2;; esac
source "$(dirname -- "$0")/../tools/test-toolchain.sh"
# NaN/Inf/signed-zero checks must retain IEEE behavior even in binfast.
fpflags=(-O"$opt")
if [ "$1" = nantst ] && [ "$opt" = fast ]; then fpflags+=(-fno-fast-math); fi
mkdir -p "bin$opt"
"$cxx" -x c++ "$1.c" -o "bin$opt/$1" "${fpflags[@]}" -march=rv64gc -mabi=lp64d \
    -latomic -static -fsigned-char -Wno-format -Wno-format-security
# Assembly listings (.txt) are off by default; set BUILD_LISTINGS=1 to write them.
if [ "${BUILD_LISTINGS:-0}" = 1 ]; then "$objdump" -d "bin$opt/$1" > "bin$opt/$1.txt"; fi
