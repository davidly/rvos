#!/bin/bash
set -euo pipefail
if [ $# -lt 1 ]; then
    echo "Usage: $0 source-basename [0|1|2|3]" >&2
    exit 2
fi
opt=${2:-2}
case "$opt" in 0|1|2|3) ;; *) echo "Invalid optimization level: $opt" >&2; exit 2;; esac
source "$(dirname -- "$0")/../tools/rust-toolchain.sh"
mkdir -p "bin$opt"
"$rustc" --edition 2021 -A unknown_lints -A linker_messages --target "$rust_target" --emit=asm,link --out-dir "bin$opt" \
    -C linker="$gcc" -C target-feature=+crt-static -C relocation-model=static \
    -C link-arg=-no-pie -C overflow-checks=off -C opt-level="$opt" "$1.rs"
