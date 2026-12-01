#!/bin/bash
set -euo pipefail
source "$(dirname -- "$0")/rust-toolchain.sh"
export RUSTC="$rustc"
export CARGO_BUILD_TARGET="$rust_target"
export CARGO_TARGET_RISCV64GC_UNKNOWN_LINUX_GNU_LINKER="$gcc"
export CARGO_TARGET_RISCV64GC_UNKNOWN_LINUX_GNU_RUSTFLAGS="-C target-feature=+crt-static -C relocation-model=static -C link-arg=-no-pie"
export CARGO_TARGET_RISCV64GC_UNKNOWN_LINUX_GNU_RUNNER="$_rvos_root/rvos"
export CC_riscv64gc_unknown_linux_gnu="$gcc"
export CXX_riscv64gc_unknown_linux_gnu="$cxx"
export AR_riscv64gc_unknown_linux_gnu="$toolchain-ar"
exec "$cargo" "$@"
