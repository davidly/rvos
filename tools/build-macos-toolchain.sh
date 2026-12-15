#!/bin/bash
set -euo pipefail
# Native Apple Silicon macOS host; output is static RISC-V 64 Linux/glibc.
if [ "$(uname -s)" != Darwin ] || [ "$(uname -m)" != arm64 ]; then
    echo "This script requires Apple Silicon macOS." >&2
    exit 1
fi
repo="$(cd -- "$(dirname -- "$0")/.." && pwd)"
work=${1:-${TMPDIR:-/tmp}/rvos-macos-build}
mkdir -p "$work"
work="$(cd "$work" && pwd)"
prefix=${2:-$repo/toolchains/riscv64-gcc-14.3.0-macos}
mkdir -p "$prefix"
prefix="$(cd "$prefix" && pwd)"
target=riscv64-buildroot-linux-gnu
linux=$work/riscv64-lp64d--glibc--stable-2025.08-1
jobs=${JOBS:-8}
cd "$work"
fetch() {
    local file=$1 url=$2 checksum=$3
    if [ ! -f "$file" ]; then
        curl -fL --retry 3 "$url" -o "$file.part"
        mv "$file.part" "$file"
    fi
    printf '%s  %s\n' "$checksum" "$file" | shasum -a 256 -c -
}
fetch linux-toolchain.tar.xz \
    https://toolchains.bootlin.com/downloads/releases/toolchains/riscv64-lp64d/tarballs/riscv64-lp64d--glibc--stable-2025.08-1.tar.xz \
    45209041e9ba5054aa9787c40bce0ac1e48b78528b6635b79dfb4253e1491ff0
fetch gcc-14.3.0.tar.xz https://ftp.gnu.org/gnu/gcc/gcc-14.3.0/gcc-14.3.0.tar.xz \
    e0dc77297625631ac8e50fa92fffefe899a4eb702592da5c32ef04e2293aca3a
fetch binutils-2.43.1.tar.xz https://ftp.gnu.org/gnu/binutils/binutils-2.43.1.tar.xz \
    13f74202a3c4c51118b797a39ea4200d3f6cfbe224da6d1d95bb938480132dfd
[ -d "$linux" ] || tar -xf linux-toolchain.tar.xz
[ -d gcc-14.3.0 ] || tar -xf gcc-14.3.0.tar.xz
[ -d binutils-2.43.1 ] || tar -xf binutils-2.43.1.tar.xz
# glibc exposes trap-control symbols on RISC-V, but they are warning stubs.
# Keep IEEE flags/rounding support while correctly reporting no trap support.
if ! grep -Fq 'RISC-V glibc has only warning stubs' gcc-14.3.0/libgfortran/config/fpu-glibc.h; then
    patch -d gcc-14.3.0 -p1 < "$repo/tools/patches/gcc-14.3.0-riscv-fenv.patch"
fi
mkdir -p "$prefix/$target" binutils-build gcc-build
# Reuse target libraries and headers, never the Linux host executables.
cp -a "$linux/$target/sysroot" "$prefix/$target/"
cp -a "$linux/$target/lib" "$prefix/$target/"
cp -a "$linux/$target/include" "$prefix/$target/"
cd "$work/binutils-build"
if [ ! -f Makefile ]; then
 "$work/binutils-2.43.1/configure" --target="$target" --prefix="$prefix" --with-sysroot="$prefix/$target/sysroot" --with-system-zlib --disable-nls --disable-werror --disable-gdb --disable-sim --disable-gprofng --disable-plugins
fi
make MAKEINFO=true -j"$jobs" all-binutils all-gas all-ld
make MAKEINFO=true install-binutils install-gas install-ld
export PATH="$prefix/bin:$PATH"
cd "$work/gcc-build"
if [ ! -f Makefile ]; then
 "$work/gcc-14.3.0/configure" --target="$target" --prefix="$prefix" --with-sysroot="$prefix/$target/sysroot" --disable-werror --with-system-zlib --with-arch=rv64gc --with-abi=lp64d --enable-languages=c,c++,fortran --enable-__cxa_atexit --enable-threads=posix --enable-tls --with-gnu-as --with-gnu-ld --disable-multilib --disable-nls --disable-libssp --disable-libquadmath --disable-libquadmath-support --disable-decimal-float --without-zstd --disable-plugin --disable-lto --with-gmp=/opt/homebrew/opt/gmp --with-mpfr=/opt/homebrew/opt/mpfr --with-mpc=/opt/homebrew/opt/libmpc --with-isl=/opt/homebrew/opt/isl
fi
make MAKEINFO=true -j"$jobs" all-gcc
make MAKEINFO=true install-gcc
mkdir -p "$prefix/lib/gcc/$target/14.3.0"
cp -a "$linux/lib/gcc/$target/14.3.0/"*.o "$linux/lib/gcc/$target/14.3.0/"*.a "$prefix/lib/gcc/$target/14.3.0/"
if [ -d "$linux/lib/gcc/$target/14.3.0/finclude" ]; then
 cp -a "$linux/lib/gcc/$target/14.3.0/finclude" "$prefix/lib/gcc/$target/14.3.0/"
fi
for tool in gcc g++ gfortran; do
 ln -sf "$target-$tool" "$prefix/bin/riscv64-linux-gnu-$tool"
done
# Build the Fortran runtime, which is not included in the Bootlin SDK.
make MAKEINFO=true WARN_FLAGS="-Wall -Wextra" -j"$jobs" all-target-libgcc all-target-libgfortran
make MAKEINFO=true install-target-libgfortran
printf 'Installed macOS RISC-V toolchain: %s\n' "$prefix"
