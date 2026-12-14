#!/usr/bin/env python3
"""Build the six emulators, plus ntvdm, ntvcm and ntvao, for each guest ISA (Python 3.7+).

Run from any directory. Sibling checkouts and installed cross-compilers are
required. Outputs are <target-repo>/bin/<inner>, or x64os/x32bin/<inner>.
"""
import argparse
import concurrent.futures
import json
import struct
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile
import time

NAMES = ('rvos', 'armos', 'm68', 'sparcos', 'x64os', 'x32os')
# The 8086/DOS, Z80/CP/M and 6502/Apple 1 emulators run nested too, but aren't hosts.
INNERS = NAMES + ('ntvdm', 'ntvcm', 'ntvao')
CPUS = {'rvos': 'riscv', 'armos': 'arm64', 'm68': 'm68000', 'sparcos': 'sparc', 'x64os': 'x64', 'x32os': 'x64',
        'ntvdm': 'i8086', 'ntvcm': 'x80', 'ntvao': 'mos6502'}


def repo(base, name):
    folder = 'x64os' if name == 'x32os' else name
    direct = base / folder
    if direct.is_dir(): return direct
    for path in base.iterdir():
        if path.is_dir() and path.name.lower() == folder: return path
    raise FileNotFoundError('Missing checkout: ' + str(direct))


def compiler(base, target):
    root = repo(base, target)
    defaults = {
        'rvos': root / 'toolchains/riscv64-gcc-14.3.0-macos/bin/riscv64-buildroot-linux-gnu-g++',
        'armos': root / 'toolchains/aarch64-gcc-14.3.0-macos/bin/aarch64-buildroot-linux-gnu-g++',
        'sparcos': root / 'toolchains/sparc-gcc-14.3.0-macos/bin/sparc-linux-g++',
        'x64os': root / 'toolchains/x86-64-gcc-14.3.0-macos/bin/x86_64-buildroot-linux-gnu-g++',
        'x32os': root / 'toolchains/x86-i686-gcc-14.3.0-macos/bin/i686-buildroot-linux-gnu-g++',
        'm68': Path.home() / 'outrun/8.2.0/bin/m68k-elf-g++'}
    if target == 'm68':
        host = 'macos' if sys.platform == 'darwin' else 'linux'
        for prefix in [root/('gcc-16.2.0-' + host), Path.home()/'outrun/16.2.0',
                       root/('gcc-8.2.0-' + host), Path.home()/'outrun/8.2.0']:
            candidate = prefix/'bin/m68k-elf-g++'
            if candidate.is_file():
                defaults[target] = candidate
                break
    override = os.environ.get('NESTED_' + target.upper() + '_CXX')
    if override:
        found = shutil.which(override)
        path = Path(found or override).expanduser().absolute()  # preserve SDK wrapper argv[0]
    elif defaults[target].is_file(): path = defaults[target]
    else:
        names = {'rvos': 'riscv64-linux-gnu-g++', 'armos': 'aarch64-linux-gnu-g++', 'm68': 'm68k-elf-g++',
                 'sparcos': 'sparc-linux-g++', 'x64os': 'x86_64-linux-gnu-g++', 'x32os': 'i686-linux-gnu-g++'}
        found = shutil.which(names[target])
        if not found: raise FileNotFoundError('Missing compiler: ' + str(defaults[target]) + '; set NESTED_' + target.upper() + '_CXX')
        path = Path(found)
    if not path.is_file(): raise FileNotFoundError('Missing compiler: ' + str(path))
    return str(path)


def run(command, cwd, log):
    log.write('$ ' + ' '.join(shlex.quote(str(arg)) for arg in command) + '\n'); log.flush()
    subprocess.run([str(arg) for arg in command], cwd=str(cwd), stdout=log, stderr=subprocess.STDOUT, check=True)


def validate_elf(binary, target):
    data = binary.read_bytes()
    expected = {'rvos': (2, 243), 'armos': (2, 183), 'm68': (1, 4), 'sparcos': (1, 2), 'x64os': (2, 62), 'x32os': (1, 3)}
    if data[:4] != b'\x7fELF': raise ValueError('Not an ELF executable: ' + str(binary))
    endian = '<' if data[5] == 1 else '>'
    machine = struct.unpack_from(endian + 'H', data, 18)[0]
    if (data[4], machine) != expected[target]: raise ValueError('Wrong target ISA: ' + str(binary))
    if data[4] == 2:
        offset = struct.unpack_from(endian + 'Q', data, 32)[0]
        size, count = struct.unpack_from(endian + 'HH', data, 54)
    else:
        offset = struct.unpack_from(endian + 'I', data, 28)[0]
        size, count = struct.unpack_from(endian + 'HH', data, 42)
    if any(struct.unpack_from(endian + 'I', data, offset + index * size)[0] == 3 for index in range(count)):
        raise ValueError('Executable needs a dynamic interpreter: ' + str(binary))


def build(base, target, inner, cxx, work):
    start = time.monotonic()
    source = repo(base, inner)
    shared = 'x64os' if inner == 'x32os' else inner
    directory = work / target / inner; directory.mkdir(parents=True, exist_ok=True)
    logpath = directory / 'build.log'
    binary = directory / inner
    flags = ['-O2', '-DNDEBUG', '-D' + inner.upper(), '-fsigned-char', '-ffunction-sections', '-fdata-sections']
    includes = ['-I' + str(source)]
    files = [source / (shared + '.cxx'), source / (CPUS[inner] + '.cxx')]
    libraries = ['-lm']
    with logpath.open('w') as log:
        macros = subprocess.check_output([cxx, '-dM', '-E', '-x', 'c++', '/dev/null']).decode()
        if target in ('m68', 'sparcos'): flags += ['-DTARGET_BIG_ENDIAN']
        if target == 'rvos': flags += ['-march=rv64gc', '-mabi=lp64d']; libraries += ['-latomic']
        elif target == 'armos': flags += ['-march=armv8-a']
        elif target == 'sparcos': flags += ['-mcpu=v8']
        elif target in ('x64os', 'x32os'):
            flags += ['-fcf-protection=none', '-U_FORTIFY_SOURCE']
            if target == 'x32os':
                # Match guest float/double widths instead of retaining x87 intermediates.
                flags += ['-msse2', '-mfpmath=sse']
        if target == 'm68':
            runtime = repo(base, 'm68') / 'c_tests'
            # newlib68.c includes linuxem.h, which the ntv* checkouts lack; use m68's.
            includes += ['-I' + str(runtime), '-I' + str(runtime / 'bits'), '-I' + str(repo(base, 'm68'))]
            flags += ['-mcpu=68000', '-fno-use-cxa-atexit']
            # Build the CRT/BSP in a private directory: never overwrite c_tests objects.
            assembler = str(Path(cxx).with_name('m68k-elf-as'))
            run([assembler, '-mcpu=68000', runtime / 'm68start.s', '-o', directory / 'm68start.o'], directory, log)
            files += [runtime / 'newlib68.c', directory / 'm68start.o']
            if os.environ.get('M68_IEEE_COMPAT', '1') != '0':
                files += [runtime / 'm68_ieee_compat.c']
                flags += ['@' + str(runtime / 'm68_ieee_compat.flags')]
            flags += ['-Wl,--section-start=.init=0x4000']
        # -x c++ is needed for the newlib BSP's .c extension; compile objects separately.
        objects = []
        # SPARC quad math always uses the bundled SoftFloat so nested results match
        # every host build; native binary128 types and libquadmath differ in rounding.
        software_quad = inner == 'sparcos'
        if software_quad:
            flags += ['-DSPARCOS_SOFTFLOAT']
            softfloat = source / 'third_party/softfloat'
            softflags = ['-DSOFTFLOAT_FAST_INT64', '-DINLINE_LEVEL=0',
                         '-I' + str(softfloat), '-I' + str(softfloat/'source/include'),
                         '-I' + str(softfloat/'source/8086-SSE')]
            for index, path in enumerate(sorted((softfloat/'source').glob('*.c')) +
                                         sorted((softfloat/'source/8086-SSE').glob('*.c'))):
                obj = directory / ('softfloat%d.o' % index)
                run([cxx, *flags, *softflags, '-x', 'c', '-c', path, '-o', obj], directory, log)
                objects.append(obj)
        for index, path in enumerate(files):
            if path.suffix == '.o': objects.append(path); continue
            obj = directory / ('source%d.o' % index)
            run([cxx, *flags, *includes, '-x', 'c++', '-c', path, '-o', obj], directory, log)
            objects.append(obj)
        run([cxx, *flags, *objects, '-static', '-Wl,--gc-sections', '-o', binary, *libraries], directory, log)
    validate_elf(binary, target)
    destination = repo(base, target) / ('x32bin' if target == 'x32os' else 'bin') / inner
    destination.parent.mkdir(exist_ok=True)
    temporary = destination.with_name(destination.name + '.building')
    shutil.copy2(binary, temporary); temporary.chmod(0o755); temporary.replace(destination)
    if software_quad:
        shutil.copy2(source/'third_party/softfloat/COPYING.txt', destination.parent/'SoftFloat-LICENSE.txt')
    return {'target': target, 'inner': inner, 'binary': str(destination), 'seconds': round(time.monotonic()-start, 2), 'log': str(logpath)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--workspace', type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument('--target', action='append', choices=NAMES)
    parser.add_argument('--inner', action='append', choices=INNERS)
    parser.add_argument('-j', '--jobs', type=int, default=2)
    parser.add_argument('--build-dir', type=Path)
    args = parser.parse_args()
    if args.jobs < 1: parser.error('jobs must be positive')
    base = args.workspace.resolve()
    work = (args.build_dir or Path(tempfile.mkdtemp(prefix='nested-emulator-build-'))).resolve(); work.mkdir(parents=True, exist_ok=True)
    targets = args.target or NAMES; inners = args.inner or INNERS
    compilers = {target: compiler(base, target) for target in targets}
    print('Build logs: ' + str(work), flush=True)
    results = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futures = {pool.submit(build, base, target, inner, compilers[target], work): (target, inner) for target in targets for inner in inners}
        for future in concurrent.futures.as_completed(futures):
            target, inner = futures[future]
            try:
                result = future.result(); print('%s -> %s: built' % (inner, target), flush=True)
            except Exception as error:
                result = {'target': target, 'inner': inner, 'error': str(error), 'log': str(work/target/inner/'build.log')}
                print('%s -> %s: FAILED (%s)' % (inner, target, result['log']), flush=True)
            results.append(result)
    (work/'results.json').write_text(json.dumps(results, indent=2)+'\n')
    return int(any('error' in result for result in results))


if __name__ == '__main__': raise SystemExit(main())
