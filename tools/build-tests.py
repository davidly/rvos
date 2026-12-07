#!/usr/bin/env python3
"""Build local Linux-target test binaries on Linux or Windows.

Used by mall.sh/mall.bat. No shell PATH changes or WSL bridge are needed
for Windows builds. BUILD_JOBS bounds compiler subprocess concurrency.
"""
import argparse
import concurrent.futures
import json
import os
import platform
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
TARGETS = {'armos': 'aarch64-buildroot-linux-gnu', 'rvos': 'riscv64-buildroot-linux-gnu',
           'x64os': 'x86_64-buildroot-linux-gnu', 'x32os': 'i686-buildroot-linux-gnu'}
OPTS = ['0', '1', '2', '3', 'fast']

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('suite', choices=['c', 'fortran'])
    parser.add_argument('--bits', choices=['32', '64'], default='64')
    parser.add_argument('--app', help='Build one source basename')
    parser.add_argument('--opt', choices=OPTS, help='Build one optimization level')
    parser.add_argument('--listings', action='store_true',
                        default=os.environ.get('BUILD_LISTINGS') == '1',
                        help='Also write objdump disassembly next to each binary (.txt, off by default; '
                             'BUILD_LISTINGS=1 also enables it)')
    parser.add_argument('-j', '--jobs', type=int, default=int(os.environ.get('BUILD_JOBS', '6')))
    args = parser.parse_args()
    if args.jobs < 1: parser.error('jobs must be positive')
    name = ROOT.name.lower()
    if name == 'x64os' and args.bits == '32': name = 'x32os'
    target = TARGETS[name]
    host = 'windows-x64' if os.name == 'nt' else 'linux'
    overrides = {'armos':'ARMOS_TOOLCHAIN', 'rvos':'RVOS_TOOLCHAIN', 'x64os':'X64OS_TOOLCHAIN', 'x32os':'X32OS_TOOLCHAIN'}
    prefix = Path(os.environ.get(overrides[name], str(ROOT / 'toolchains' / (target + '-' + host))))
    exe = '.exe' if os.name == 'nt' else ''
    # Without the bundled cross toolchain, a Linux host whose CPU matches the
    # target (e.g. riscv64 Linux for rvos) builds with its native compilers.
    native_machine = {'armos': 'aarch64', 'rvos': 'riscv64', 'x64os': 'x86_64'}.get(name)
    native = (os.name != 'nt' and overrides[name] not in os.environ and not prefix.is_dir()
              and native_machine is not None and platform.machine() == native_machine)
    def tool(tool_name):
        if native: return Path(shutil.which(tool_name) or tool_name)
        return prefix / 'bin' / (target + '-' + tool_name + exe)
    gcc = tool('gcc')
    cxx = tool('g++')
    fort = tool('gfortran')
    objdump = tool('objdump')
    clang = os.environ.get('CLANGXX') or shutil.which('clang++')
    if not clang and os.name == 'nt':
        clang = str(Path(os.environ.get('ProgramFiles', r'C:\Program Files')) / 'LLVM/bin/clang++.exe')
    profile = json.loads((ROOT/'test_suites.json').read_text())['profiles'][name]
    suite_id = args.suite
    suite = next(s for s in profile['suites'] if s['id'] == suite_id)
    apps = []
    for segment in suite['segments']:
        for app in segment.get('apps', '').split():
            if segment.get('if_source') and not (ROOT / segment['if_source'].format(app=app)).is_file(): continue
            if app not in apps: apps.append(app)
    if args.suite == 'c':
        extras = 'tprintf na wumpus' + (' tdczva' if name == 'armos' else '')
        for app in extras.split():
            if (ROOT/'c_tests'/(app+'.c')).is_file() and app not in apps: apps.append(app)
    if args.app: apps = [args.app]
    cwd = ROOT / ('c_tests' if args.suite == 'c' else 'f_tests')
    x86 = name in ('x64os', 'x32os')
    options = [args.opt] if args.opt else (['2'] if args.suite == 'fortran' and x86 else OPTS)
    compilers = ['gcc', 'clang'] if args.suite == 'c' and name != 'rvos' else ['gcc']
    required = [cxx if args.suite == 'c' else fort] + ([objdump] if args.listings else [])
    if 'clang' in compilers: required.append(Path(clang or '__missing_clang__'))
    for tool in required:
        if not tool.is_file(): parser.error('Missing compiler/tool: ' + str(tool))
    def run(command, output=None):
        command = [str(x) for x in command]
        result = subprocess.run(command, cwd=cwd, stdout=output or subprocess.PIPE, stderr=subprocess.PIPE)
        if result.returncode:
            raise RuntimeError(' '.join(command) + '\n' + result.stderr.decode(errors='replace') +
                               (result.stdout.decode(errors='replace') if result.stdout else ''))
    def build(item):
        app, opt, compiler = item
        if args.suite == 'fortran':
            source = next((cwd/(app+ext) for ext in ('.for','.f90') if (cwd/(app+ext)).is_file()), None)
            if source is None: raise RuntimeError('Missing Fortran source: ' + app)
            folder = ('x32bin' if name == 'x32os' else 'bin') if x86 else 'bin'+opt
            output = cwd / folder / (app if x86 else app+'.elf')
            command = [fort, '-O'+opt, '-static', source, '-o', output]
        else:
            folder = ('x32' if name == 'x32os' else '') + ('clangbin' if compiler == 'clang' else 'bin') + opt
            output = cwd / folder / app
            command = [clang if compiler == 'clang' else cxx]
            if compiler == 'clang' and not native:
                command += ['--target='+target, '--sysroot='+str(prefix/target/'sysroot'),
                            '--gcc-toolchain='+str(prefix), '--ld-path='+str(prefix/'bin'/(target+'-ld'+exe))]
            if compiler == 'clang': command += ['-Wno-implicit-const-int-float-conversion']
            command += ['-x','c++','-O'+opt,'-static','-fsigned-char','-Wno-format','-Wno-format-security',
                        '-ffunction-sections','-fdata-sections','-Wl,--gc-sections','-std=c++14']
            if app == 'nantst' and opt == 'fast': command += ['-fno-fast-math']
            if name == 'armos': command += ['-march=armv8-a','-mno-outline-atomics']
            elif name == 'rvos': command += ['-march=rv64gc','-mabi=lp64d']
            else:
                command += ['-mpopcnt','-fcf-protection=none','-U_FORTIFY_SOURCE']
                if name == 'x32os':
                    if compiler == 'gcc': command += ['-msse2','-mfpmath=sse']
                    elif app != 'tatomic': command += ['-march=i386']
            command += [app+'.c','-o',output,'-lm','-pthread']
            if name == 'rvos': command += ['-latomic']
        output.parent.mkdir(parents=True,exist_ok=True)
        run(command)
        if args.listings:
            with output.with_suffix('.txt').open('wb') as disassembly: run([objdump,'-d',output],disassembly)
        print(f'{name}: {app} -O{opt} ({compiler if args.suite == "c" else "Fortran"})',flush=True)
    tasks = [(app,opt,compiler) for app in apps for opt in options for compiler in compilers]
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        pending = [pool.submit(build, item) for item in tasks]
        try:
            for future in concurrent.futures.as_completed(pending): future.result()
        except BaseException:
            for future in pending: future.cancel()
            raise
    if args.suite == 'c' and not args.app:
        assembly = {'armos':'e_arm sieve_arm tdczva tttu_arm tfpnan_arm', 'rvos':'tins sieve_rv e_rv tttu_rv tfpnan_rv',
                    'x64os':'e_x64 sieve_x64 tttu_x64 xlat64 incdec64 pushpop64 string64 jmpcall64 sse2_64 muldiv64 tfildstp bt_bts64 rotate64 bcd64 lzcnt64 movrs zext64',
                    'x32os':'e_x32 sieve_x32 tttu_x32 aaxlat32 aaaaas pushpop32 jmpcall32 x87tst32 rotate32'}[name].split()
        for app in assembly:
            output=cwd/(app+('.elf' if x86 else ''))
            command=[gcc,app+'.s','-static','-o',output]
            if x86 or (name=='armos' and app not in ('tttu_arm','tfpnan_arm')): command+=['-nostdlib']
            if name=='armos':command+=['-march=armv8-a','-pthread']
            if name=='rvos':command+=['-march=rv64gcv','-mabi=lp64d','-mcmodel=medany','-latomic']
            run(command)
            if args.listings:
                with output.with_suffix('.txt').open('wb') as disassembly:run([objdump,'-d',output],disassembly)
            print(name+': assembly '+app,flush=True)
    print(f'Built {len(tasks)} {args.suite} test variants for {name}',flush=True)

if __name__=='__main__':
    try:main()
    except (OSError,RuntimeError) as error:
        print(error,file=sys.stderr);sys.exit(1)
