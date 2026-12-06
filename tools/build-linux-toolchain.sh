#!/bin/bash
set -euo pipefail
# Builds the RISC-V cross toolchain on a Linux host whose CPU can't run the
# x86_64-hosted Bootlin SDK (e.g. arm64 Linux such as a Raspberry Pi).
# Output is static RISC-V 64 Linux/glibc, matching the bundled toolchain:
# GCC 14.3.0 and binutils 2.43.1 built from source, with target headers and
# libraries from Bootlin's riscv64-lp64d--glibc--stable-2025.08-1 SDK.
# Requires: build-essential curl libgmp-dev libmpfr-dev libmpc-dev libisl-dev
# zlib1g-dev flex bison.
if [ "$(uname -s)" != Linux ]; then
    echo "This script requires Linux; use build-macos-toolchain.sh on macOS." >&2
    exit 1
fi
# GCC's build makes wrapper programs such as "as" in its build directory, so a
# "." or empty PATH entry would make the host compiler run the RISC-V tools.
PATH=$(printf '%s' "$PATH" | tr ':' '\n' | grep -v -x -e '' -e '\.' | paste -sd:)
repo="$(cd -- "$(dirname -- "$0")/.." && pwd)"
work=${1:-${TMPDIR:-/tmp}/rvos-linux-build}
mkdir -p "$work"
work="$(cd "$work" && pwd)"
prefix=${2:-$repo/toolchains/riscv64-buildroot-linux-gnu-linux}
mkdir -p "$prefix"
prefix="$(cd "$prefix" && pwd)"
target=riscv64-buildroot-linux-gnu
linux=$work/riscv64-lp64d--glibc--stable-2025.08-1
jobs=${JOBS:-$(nproc)}
cd "$work"
fetch() {
    local file=$1 url=$2 checksum=$3
    if [ ! -f "$file" ]; then
        curl -fL --retry 3 "$url" -o "$file.part"
        mv "$file.part" "$file"
    fi
    printf '%s  %s\n' "$checksum" "$file" | sha256sum -c -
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
mkdir -p "$prefix/$target" binutils-build gcc-build
# Reuse target libraries and headers, never the SDK's x86_64 host executables.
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
 "$work/gcc-14.3.0/configure" --target="$target" --prefix="$prefix" --with-sysroot="$prefix/$target/sysroot" --disable-werror --with-system-zlib --with-arch=rv64gc --with-abi=lp64d --enable-languages=c,c++,fortran --enable-__cxa_atexit --enable-threads=posix --enable-tls --with-gnu-as --with-gnu-ld --disable-multilib --disable-nls --disable-libssp --disable-libquadmath --disable-libquadmath-support --disable-decimal-float --without-zstd --disable-plugin --disable-lto
fi
make MAKEINFO=true -j"$jobs" all-gcc
make MAKEINFO=true install-gcc
mkdir -p "$prefix/lib/gcc/$target/14.3.0"
cp -a "$linux/lib/gcc/$target/14.3.0/"*.o "$linux/lib/gcc/$target/14.3.0/"*.a "$prefix/lib/gcc/$target/14.3.0/"
if [ -d "$linux/lib/gcc/$target/14.3.0/finclude" ]; then
 cp -a "$linux/lib/gcc/$target/14.3.0/finclude" "$prefix/lib/gcc/$target/14.3.0/"
fi
# Build the Fortran runtime, which is not included in the Bootlin SDK.
make MAKEINFO=true WARN_FLAGS="-Wall -Wextra" -j"$jobs" all-target-libgcc all-target-libgfortran
make MAKEINFO=true install-target-libgfortran
printf 'Installed Linux RISC-V toolchain: %s\n' "$prefix"
