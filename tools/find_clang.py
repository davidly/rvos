"""Locate clang++ for both the single-test and full-suite builders."""
import os
from pathlib import Path
import shutil
import subprocess
import sys


def find_clang():
    override = os.environ.get('CLANGXX')
    if override:
        return shutil.which(override)
    # Prefer Homebrew LLVM to Apple's system Clang for RISC-V cross builds.
    if sys.platform == 'darwin' and shutil.which('brew'):
        prefix = subprocess.run(['brew', '--prefix', 'llvm'], capture_output=True, text=True)
        if prefix.returncode == 0:
            clang = shutil.which(str(Path(prefix.stdout.strip()) / 'bin/clang++'))
            if clang:
                return clang
    clang = shutil.which('clang++')
    if clang:
        return clang
    if os.name == 'nt':
        return shutil.which(str(Path(os.environ.get('ProgramFiles', r'C:\Program Files')) / 'LLVM/bin/clang++.exe'))
    # Some distributions install only versioned drivers. Compare majors numerically.
    versions = set()
    for directory in os.get_exec_path():
        for path in Path(directory).glob('clang++-[0-9]*'):
            major = path.name.split('-')[-1]
            if major.isdecimal():
                versions.add(int(major))
    for major in sorted(versions, reverse=True):
        clang = shutil.which('clang++-' + str(major))
        if clang:
            return clang
    return None


if __name__ == '__main__':
    driver = find_clang()
    if not driver:
        sys.exit('Missing clang++ (set CLANGXX to the compiler executable)')
    print(driver)
