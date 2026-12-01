#!/bin/bash
set -euo pipefail
if [ "$(uname -s)" != Darwin ] || [ "$(uname -m)" != arm64 ]; then
    echo "This installer requires Apple Silicon macOS." >&2
    exit 1
fi
repo="$(cd -- "$(dirname -- "$0")/.." && pwd)"
export CARGO_HOME="$repo/toolchains/rust/cargo"
export RUSTUP_HOME="$repo/toolchains/rust/rustup"
version=${RVOS_RUST_TOOLCHAIN:-1.100.1}
target=riscv64gc-unknown-linux-gnu
if [ -x "$CARGO_HOME/bin/rustup" ]; then
    "$CARGO_HOME/bin/rustup" toolchain install "$version" --profile minimal --target "$target"
else
    work=$(mktemp -d "${TMPDIR:-/tmp}/rvos-rust-install.XXXXXX")
    trap 'rm -rf "$work"' EXIT
    url=https://static.rust-lang.org/rustup/dist/aarch64-apple-darwin/rustup-init
    curl -fL --retry 3 "$url" -o "$work/rustup-init"
    curl -fL --retry 3 "$url.sha256" -o "$work/rustup-init.sha256"
    (cd "$work" && shasum -a 256 -c rustup-init.sha256)
    chmod +x "$work/rustup-init"
    RUSTUP_INIT_SKIP_PATH_CHECK=yes "$work/rustup-init" -y --no-modify-path \
        --profile minimal --default-toolchain "$version" --target "$target"
fi
"$CARGO_HOME/bin/rustup" run "$version" rustc --version
