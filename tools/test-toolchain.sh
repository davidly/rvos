#!/bin/bash
_rvos_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
if [ "$(uname -s)" = Darwin ]; then
    _rvos_default="$_rvos_root/toolchains/riscv64-gcc-14.3.0-macos/bin/riscv64-buildroot-linux-gnu"
else
    _rvos_default="$_rvos_root/toolchains/riscv64-buildroot-linux-gnu-linux/bin/riscv64-buildroot-linux-gnu"
fi
# Override the full executable prefix to select another Linux cross-toolchain.
toolchain=${RISCV_TOOLCHAIN_PREFIX:-$_rvos_default}
gcc="$toolchain-gcc"
cxx="$toolchain-g++"
gfortran="$toolchain-gfortran"
objdump="$toolchain-objdump"
# Clang compiles against the GCC toolchain's sysroot, libraries, and linker.
clangxx="${CLANGXX:-/opt/homebrew/opt/llvm/bin/clang++}"
compiler_target=riscv64-buildroot-linux-gnu
toolchain_root="$(cd -- "$(dirname -- "$toolchain")/.." 2>/dev/null && pwd || true)"
# Without the bundled cross toolchain, riscv64 Linux uses its native compilers.
if [ "$(uname -s)" = Linux ] && [ "$(uname -m)" = riscv64 ] && \
   [ -z "${RISCV_TOOLCHAIN_PREFIX:-}" ] && [ ! -x "$gcc" ]; then
    gcc=$(command -v gcc || echo gcc)
    cxx=$(command -v g++ || echo g++)
    gfortran=$(command -v gfortran || echo gfortran)
    objdump=$(command -v objdump || echo objdump)
fi
