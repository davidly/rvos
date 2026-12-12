"""fesetround() in a guest must change how arithmetic and conversions round."""
from fractions import Fraction
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
NAME, TRIPLE = 'rvos', 'riscv64-buildroot-linux-gnu'
SUFFIX = '.exe' if os.name == 'nt' else ''

MODES = ('FE_TONEAREST', 'FE_DOWNWARD', 'FE_UPWARD', 'FE_TOWARDZERO')
PAIRS = ((1.0, 3.0), (-1.0, 3.0), (0.1, 0.7), (1e300, -3e-5), (5e-324, 3.0), (1e-200, 1e-120), (1.7e308, 1.7e308), (16777217.0, 1e-30))
INTEGERS = (16777217, 16777219, 9007199254740993, 9223372036854775807, 3)

SOURCE = r"""#include <fenv.h>
#include <stdio.h>
#include <stdint.h>
static const double pairs[][2] = { @PAIRS@ };
static const int64_t integers[] = { @INTEGERS@ };
int main( void )
{
    static const int modes[] = { @MODES@ };
    for ( int m = 0; m < 4; m++ )
    {
        if ( fesetround( modes[ m ] ) || fegetround() != modes[ m ] )
            return 1;
        for ( unsigned i = 0; i < sizeof( pairs ) / sizeof( pairs[ 0 ] ); i++ )
        {
            volatile double a = pairs[ i ][ 0 ], b = pairs[ i ][ 1 ], r;
            volatile float fa = (float) 0.1f * ( i + 1 ), fb = 3.0f, f;
            r = a + b; printf( "%d add %u %a\n", m, i, r );
            r = a - b; printf( "%d sub %u %a\n", m, i, r );
            r = a * b; printf( "%d mul %u %a\n", m, i, r );
            r = a / b; printf( "%d div %u %a\n", m, i, r );
            r = __builtin_sqrt( b < 0 ? -b : b ); printf( "%d sqrt %u %a\n", m, i, r );
            r = __builtin_fma( a, b, 0.3 ); printf( "%d fma %u %a\n", m, i, r );
            f = (float) a; printf( "%d narrow %u %a\n", m, i, f );
            fa = (float) ( i + 1 ); f = fa / fb; printf( "%d divf %u %a\n", m, i, f );
        }
        for ( unsigned i = 0; i < sizeof( integers ) / sizeof( integers[ 0 ] ); i++ )
            for ( int negative = 0; negative < 2; negative++ )
            {
                volatile int64_t v = negative ? -integers[ i ] : integers[ i ];
                volatile double d = (double) v;
                volatile float f = (float) v;
                printf( "%d inttod %u %a\n", m, i * 2 + negative, d );
                printf( "%d inttof %u %a\n", m, i * 2 + negative, f );
            }
    }
    return 0;
}
"""


def floor_root(square, ulp):
    """The largest multiple of ulp that is not above sqrt(square), and whether it is exact."""
    scaled = square / (ulp * ulp)
    n = scaled.numerator // scaled.denominator
    low, high = 0, 1 << (n.bit_length() // 2 + 1)
    while low < high:
        middle = (low + high + 1) // 2
        if middle * middle <= n:
            low = middle
        else:
            high = middle - 1
    return low, low * low == scaled


def round_fraction(value, mode, precision=53, emin=-1022, emax=1023, root=False):
    """Round an exact fraction (or its square root) to a float or double. Returns a Fraction, or an infinity."""
    negative = value < 0
    value = abs(value)
    if value == 0:
        return value
    e = value.numerator.bit_length() - value.denominator.bit_length()
    if Fraction(2) ** e > value:
        e -= 1
    if root:
        e //= 2
    ulp = Fraction(2) ** (max(e, emin) - precision + 1)
    if root:
        n, exact = floor_root(value, ulp)
        above_half = (n + Fraction(1, 2)) ** 2 < value / (ulp * ulp)
        tie = False
    else:
        n = value // ulp
        rest = value / ulp - n
        exact, above_half, tie = rest == 0, rest > Fraction(1, 2), rest == Fraction(1, 2)
    if mode == 0:
        up = above_half or (tie and n & 1)
    else:
        up = not exact and mode == (1 if negative else 2)
    result = (n + (1 if up else 0)) * ulp
    if result >= Fraction(2) ** (emax + 1):
        if mode == 0 or mode == (1 if negative else 2):
            return float('-inf') if negative else float('inf')
        result = (2 - Fraction(2) ** (1 - precision)) * Fraction(2) ** emax
    return -result if negative else result


def expected_results():
    single = dict(precision=24, emin=-126, emax=127)
    results = {}
    for mode in range(4):
        for i, (x, y) in enumerate(PAIRS):
            a, b = Fraction(x), Fraction(y)
            for op, value in (('add', a + b), ('sub', a - b), ('mul', a * b), ('div', a / b)):
                results[mode, op, i] = round_fraction(value, mode)
            results[mode, 'sqrt', i] = round_fraction(abs(b), mode, root=True)
            if mode:  # the emulators don't all fuse in the default mode
                results[mode, 'fma', i] = round_fraction(a * b + Fraction(0.3), mode)
            results[mode, 'narrow', i] = round_fraction(a, mode, **single)
            results[mode, 'divf', i] = round_fraction(Fraction(i + 1, 3), mode, **single)
        for i, value in enumerate(v for n in INTEGERS for v in (n, -n)):
            results[mode, 'inttod', i] = round_fraction(Fraction(value), mode)
            results[mode, 'inttof', i] = round_fraction(Fraction(value), mode, **single)
    return results


class FloatingPointRoundingTests(unittest.TestCase):
    def test_fesetround_changes_results(self):
        compilers = sorted((ROOT/'toolchains').glob('*/bin/' + TRIPLE + '-gcc' + SUFFIX))
        emulator = ROOT/(NAME + SUFFIX)
        if not compilers or not emulator.is_file():
            self.skipTest('Install the local cross-compiler and build ' + NAME + ' first')
        with tempfile.TemporaryDirectory(prefix=NAME + '-rounding-') as directory:
            source, binary = Path(directory)/'rounding.c', Path(directory)/'rounding.elf'
            source.write_text(SOURCE.replace('@PAIRS@', ', '.join('{ %s, %s }' % (a.hex(), b.hex()) for a, b in PAIRS))
                                    .replace('@INTEGERS@', ', '.join('%dLL' % n for n in INTEGERS))
                                    .replace('@MODES@', ', '.join(MODES)))
            built = None
            for compiler in compilers:  # toolchains for other hosts may be installed too
                try:
                    built = subprocess.run([str(compiler), '-O2', '-static', '-frounding-math', '-ffp-contract=off', str(source), '-o', str(binary), '-lm'],
                                           capture_output=True, text=True)
                    break
                except OSError:
                    continue
            if built is None:
                self.skipTest('No cross-compiler in toolchains runs on this machine')
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            result = subprocess.run([str(emulator), str(binary)], cwd=directory, capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        actual = {}
        for line in result.stdout.splitlines():
            mode, op, i, value = line.split()
            value = float.fromhex(value)
            actual[int(mode), op, int(i)] = value if value in (float('inf'), float('-inf')) else Fraction(value)
        wrong = []
        for key, value in sorted(expected_results().items()):
            if actual.get(key) != value:
                wrong.append('%s %s %d: got %s' % (MODES[key[0]], key[1], key[2], actual.get(key)))
        self.assertEqual(wrong, [])


if __name__ == '__main__':
    unittest.main()
