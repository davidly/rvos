#!/bin/bash
# Build the release emulator as a static RISC-V 64 Linux executable.
set -euo pipefail
if [ $# -gt 1 ]; then
    echo "Usage: $0 [output-file]" >&2
    exit 2
fi
script_dir="$(cd -- "$(dirname -- "$0")" && pwd)"
source "$script_dir/tools/test-toolchain.sh"
output=${1:-$script_dir/rvos.elf}
"$cxx" -DRVOS -DNDEBUG -O3 -I "$script_dir" \
    -mcmodel=medany -march=rv64gc -mabi=lp64d \
    "$script_dir/rvos.cxx" "$script_dir/riscv.cxx" \
    -o "$output" -static -latomic -lm
printf 'Built static RISC-V 64 emulator: %s\n' "$output"
