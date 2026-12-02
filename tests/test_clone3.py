"""Windows guests must receive errors, not assertions, for unsupported threads."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

@unittest.skipUnless(os.name == 'nt', 'Windows syscall fallback')
class Clone3FallbackTests(unittest.TestCase):
    def test_clone3_and_pthread_create_return_errors(self):
        gcc = ROOT/'toolchains/riscv64-buildroot-linux-gnu-windows-x64/bin/riscv64-buildroot-linux-gnu-gcc.exe'
        emulator = ROOT/'rvos.exe'
        if not gcc.is_file() or not emulator.is_file():
            self.skipTest('Install the local cross-compiler and build rvos first')
        with tempfile.TemporaryDirectory(prefix='rvos-clone3-') as directory:
            cwd = Path(directory)
            source = cwd/'clone3.c'
            source.write_text(r"""#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <unistd.h>
static volatile int ran;
static void *worker(void *unused) { ran=1; return unused; }
int main(void) {
    unsigned long long args[11]={0};
    errno=0;
    if (syscall(SYS_clone3,args,sizeof(args))!=-1 || errno!=ENOSYS) return 1;
    pthread_t thread;
    if (pthread_create(&thread,0,worker,0)==0 || ran) return 2;
    puts("clone3 and pthread fallback passed");
    return 0;
}
""")
            binary = cwd/'clone3.elf'
            built = subprocess.run([str(gcc),'-O2','-static','-pthread',str(source),'-o',str(binary)],capture_output=True,text=True)
            self.assertEqual(built.returncode,0,built.stdout+built.stderr)
            result = subprocess.run([str(emulator),str(binary)],cwd=cwd,capture_output=True,text=True,timeout=30)
            self.assertEqual(result.returncode,0,result.stdout+result.stderr)
            self.assertIn('clone3 and pthread fallback passed',result.stdout)

if __name__=='__main__': unittest.main()
