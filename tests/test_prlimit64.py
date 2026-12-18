"""Exercise guest prlimit64 with a non-default stack size and real guest syscalls."""
import os
from pathlib import Path
import platform
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
EXE = '.exe' if os.name == 'nt' else ''

SOURCE = r"""
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { printf("line %d: %s (errno %d)\n", __LINE__, #x, errno); return 1; } } while (0)
#define LIMIT(pid, resource, in, out) syscall(SYS_prlimit64, pid, resource, in, out)

int main(void) {
    const uint64_t stack = 173 * 1024;
    struct pair64 { uint64_t soft, hard; } old = {0, 0}, next = {stack / 2, stack};
    unsigned long legacy[2] = {0, 0};
    long self = syscall(SYS_getpid);
    CHECK(LIMIT(0, 3, 0, &old) == 0);
    CHECK(old.soft == stack && old.hard == stack);
    CHECK(LIMIT(self, 3, &next, &next) == 0);
    CHECK(next.soft == stack && next.hard == stack);
    CHECK(syscall(SYS_getrlimit, 3, legacy) == 0);
    CHECK(legacy[0] == stack / 2 && legacy[1] == stack);
    CHECK(LIMIT(0, 3, 0, 0) == 0);
    CHECK(LIMIT(0, 16, 0, &old) == -1 && errno == EINVAL);
    CHECK(LIMIT(-1, 3, 0, &old) == -1 && errno == ESRCH);
    CHECK(LIMIT(0, 3, (void *)-1, 0) == -1 && errno == EFAULT);
    CHECK(LIMIT(0, 3, 0, (void *)-1) == -1 && errno == EFAULT);
    next.soft = stack + 1;
    CHECK(LIMIT(0, 3, &next, 0) == -1 && errno == EINVAL);
    next.hard = stack + 1;
    CHECK(LIMIT(0, 3, &next, 0) == -1 && errno == EPERM);
    CHECK(LIMIT(0, 3, 0, &old) == 0);
    CHECK(old.soft == stack / 2 && old.hard == stack);

    // Both fields are 64 bits even for 32-bit guests.
    next.soft = UINT64_C(0x123456789);
    next.hard = UINT64_C(0xabcdef012);
    CHECK(LIMIT(0, 1, &next, 0) == 0);
    CHECK(LIMIT(0, 1, 0, &old) == 0);
    CHECK(old.soft == next.soft && old.hard == next.hard);
    puts("prlimit64 passed");
    return 0;
}
"""


class PrlimitTests(unittest.TestCase):
    def test_rvos(self):
        target = 'riscv64-buildroot-linux-gnu'
        # Where tools/build-*-toolchain.sh install the guest toolchain on each host.
        if os.name == 'nt':
            default = target + '-windows-x64'
        elif platform.system() == 'Darwin':
            default = 'riscv64-gcc-14.3.0-macos'
        else:
            default = target + '-linux'
        prefix = Path(os.environ.get('RVOS_TOOLCHAIN', ROOT / 'toolchains' / default))
        cc = prefix / 'bin' / (target + '-gcc' + EXE)
        if not cc.is_file() and platform.system() == 'Linux' and platform.machine() == 'riscv64':
            cc = Path(shutil.which('gcc') or 'gcc')
        self.check_guest('rvos', cc)

    def check_guest(self, name, compiler):
        emulator = ROOT / (name + EXE)
        if not emulator.is_file() or not compiler.is_file():
            self.skipTest('Build ' + name + ' and install its guest toolchain')
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            source, binary = work / 'probe.c', work / 'probe.elf'
            source.write_text(SOURCE)
            subprocess.run([compiler, '-O2', '-static', source, '-o', binary], check=True, timeout=120)
            result = subprocess.run([emulator, '-s:173', binary], cwd=work, capture_output=True,
                                    text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn('prlimit64 passed', result.stdout)


if __name__ == '__main__':
    unittest.main()
