#!/bin/bash
# Source from the Rust helpers; isolate this checkout from Homebrew Rust.
source "$(dirname -- "${BASH_SOURCE[0]}")/test-toolchain.sh"
rust_target=riscv64gc-unknown-linux-gnu
if [ "$(uname -s)" = Darwin ]; then
    export CARGO_HOME="$_rvos_root/toolchains/rust/cargo"
    export RUSTUP_HOME="$_rvos_root/toolchains/rust/rustup"
    export RUSTUP_TOOLCHAIN=${RVOS_RUST_TOOLCHAIN:-1.100.1}
    rustc="$CARGO_HOME/bin/rustc"
    cargo="$CARGO_HOME/bin/cargo"
else
    if [ -x "$_rvos_root/toolchains/rust-linux/cargo/bin/rustup" ]; then
        export CARGO_HOME="$_rvos_root/toolchains/rust-linux/cargo"
        export RUSTUP_HOME="$_rvos_root/toolchains/rust-linux/rustup"
        export RUSTUP_TOOLCHAIN=${RVOS_RUST_TOOLCHAIN:-1.100.1}
        rustc=${RUSTC:-$CARGO_HOME/bin/rustc}
        cargo=${CARGO:-$CARGO_HOME/bin/cargo}
    else
        rustc=${RUSTC:-rustc}
        cargo=${CARGO:-cargo}
    fi
    if [ "$(uname -m)" = riscv64 ] && [ -z "${RISCV_TOOLCHAIN_PREFIX:-}" ]; then
        gcc=$(command -v gcc)
    fi
fi
