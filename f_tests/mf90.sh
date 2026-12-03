#!/bin/bash
#set -x
set -e

if [ "$1" == "" ]; then
    echo "Usage: m.sh <sourcefile> [optlevel]"
    echo "  optlevel: 0, 1, 2 (default), 3, fast"
    exit 1
fi

if [ "$2" == "" ]; then
    optlevel="2"
else
    optlevel="$2"
fi

source "$(dirname -- "$0")/../tools/test-toolchain.sh"

mkdir -p "bin$optlevel"

"$gfortran" -march=rv64gc -mabi=lp64d -O$optlevel $1.f90 -o "bin$optlevel/$1.elf" -static
# Assembly listings (.txt) are off by default; set BUILD_LISTINGS=1 to write them.
if [ "${BUILD_LISTINGS:-0}" = 1 ]; then "$objdump" -d "bin$optlevel/$1.elf" >"bin$optlevel/$1.txt"; fi

#cp $1.f90 /mnt/c/users/david/onedrive/sparcos/f_tests
#cp $1.elf /mnt/c/users/david/onedrive/sparcos/f_tests
#cp $1.txt /mnt/c/users/david/onedrive/sparcos/f_tests
