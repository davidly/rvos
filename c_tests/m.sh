#!/bin/bash
set -euo pipefail
if [ $# -lt 1 ]; then
    echo "Usage: $0 source-basename [0|1|2|3|fast] [gcc|clang|both]" >&2
    exit 2
fi
opt=${2:-2}
compilers=${3:-both}
case "$opt" in 0|1|2|3|fast) ;; *) echo "Invalid optimization level: $opt" >&2; exit 2;; esac
case "$compilers" in gcc|clang) ;; both) compilers="gcc clang";; *) echo "Invalid compiler: $compilers" >&2; exit 2;; esac
source "$(dirname -- "$0")/../tools/test-toolchain.sh"
common=(-x c++ -O"$opt" -march=rv64gc -mabi=lp64d -static -fsigned-char -Wno-format -Wno-format-security)
# NaN/Inf/signed-zero checks must retain IEEE behavior even in binfast.
if [ "$1" = nantst ] && [ "$opt" = fast ]; then common+=(-fno-fast-math); fi
for compiler in $compilers; do
    if [ "$compiler" = gcc ]; then
        out="bin$opt/$1"
        mkdir -p "bin$opt"
        "$cxx" "${common[@]}" "$1.c" -o "$out" -latomic
    else
        [ -x "$clangxx" ] || { echo "Missing Clang: $clangxx (set CLANGXX)" >&2; exit 1; }
        out="clangbin$opt/$1"
        mkdir -p "clangbin$opt"
        "$clangxx" --target="$compiler_target" --sysroot="$toolchain_root/$compiler_target/sysroot" \
            --gcc-toolchain="$toolchain_root" --ld-path="$toolchain-ld" \
            -Wno-implicit-const-int-float-conversion "${common[@]}" "$1.c" -o "$out" -latomic
    fi
    # Assembly listings (.txt) are off by default; set BUILD_LISTINGS=1 to write them.
    if [ "${BUILD_LISTINGS:-0}" = 1 ]; then "$objdump" -d "$out" > "$out.txt"; fi
done
