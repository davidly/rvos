"""Signed minima must reach sqrt as positive magnitudes, without NaN casts."""
import math
import os
import re
from pathlib import Path
import shutil
import shlex
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class MatrixSqrtTests(unittest.TestCase):
    def probe(self):
        with tempfile.TemporaryDirectory(prefix='matrix-sqrt-') as temp:
            source = Path(temp)/'probe.c'
            source.write_text('''#define main matrix_original_main
#include "''' + str(ROOT/'c_tests/mm.c') + '''"
#undef main
template <class T> bool check(T n, uint64_t expected) {
    volatile T input = n;
    double root = matrix_sqrt_magnitude(input);
    if (!std::isfinite(root) || root < 0) return false;
    return (uint64_t)root == expected;
}
int main() {
    if (!check<int8_t>(-128, 11) || !check<int8_t>(127, 11) ||
        !check<int16_t>(-32768, 181) || !check<int32_t>(INT32_MIN, 46340) ||
        !check<int64_t>(INT64_MIN, UINT64_C(3037000499)) ||
        !check<int8_t>(-1, 1) || !check<int8_t>(0, 0) || !check<int8_t>(4, 2)) return 1;
    puts("matrix sqrt signed-minimum checks passed");
    return matrix_original_main(0, nullptr);
}
''')
            compiler=shlex.split(os.environ.get('CXX', '')) or [shutil.which('clang++') or shutil.which('g++') or '']
            if not compiler[0]: self.skipTest('A native C++ compiler is required')
            binary=source.with_suffix('')
            command=compiler+['-x','c++','-std=c++14','-O2','-fsanitize=float-cast-overflow',
                     '-fno-sanitize-recover=all',str(source),'-o',str(binary)]
            p=subprocess.run(command,cwd=ROOT,capture_output=True,text=True,timeout=120)
            self.assertEqual(p.returncode,0,p.stdout+p.stderr)
            p=subprocess.run([str(binary)],
                             cwd=ROOT,capture_output=True,text=True,timeout=120)
            self.assertEqual(p.returncode,0,p.stdout+p.stderr)
            self.assertIn('matrix sqrt signed-minimum checks passed',p.stdout)
            sums=re.findall(r'^int8_t dim (\d+):.* sqrtsum (-?\d+)\.0$',p.stdout,re.M)
            self.assertEqual(len(sums),20)
            for dim,actual in sums:
                dim=int(dim);total=0
                # Independent integer oracle: wrap matrix cells to signed bytes,
                # then use exact integer square roots of their magnitudes.
                for i in range(dim):
                    for j in range(dim):
                        cell=sum((i+k+2)*((k+j+2)//(j+1)) for k in range(dim))
                        cell=(cell+128)%256-128
                        total+=math.isqrt(abs(cell))
                self.assertEqual(int(actual),(total+128)%256-128,'dimension '+str(dim))

    def test_signed_minima_and_matrix_oracle(self):
        self.probe()


if __name__ == '__main__':
    unittest.main()
