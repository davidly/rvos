#!/bin/bash
#riscv64-unknown-linux-gnu-c++ -fno-builtin -Ofast -I . -ggdb -mcmodel=medany -mabi=lp64d -march=rv64imad rvos.cxx riscv.cxx -o rvos.elf  -static --entry _start

source "$(dirname -- "$0")/tools/test-toolchain.sh"

"$cxx" -std=c++14 -D RVOS -O3 -D NDEBUG -fsigned-char -fno-builtin -I . -ggdb -mcmodel=medany -mabi=lp64d -march=rv64imadc rvos.cxx riscv.cxx -o rvos.elf -static