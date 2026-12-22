#!/usr/bin/env python3
"""Audit both builds with a matching clang, opt and LLVM development kit (LLVM 18–23)."""
from pathlib import Path
import shlex
import subprocess
import sys
from tempfile import TemporaryDirectory
from check_spec import NVN, ROOT, FLAGS

UNITS = ['nvn_vk.c', 'nvn_counters.c', 'nvn_rec.c', 'nvn_texset.c', 'nvn_stats.c', '../../../core/frame.c']


def build(directory):
    binary = Path(directory) / 'check_publish'
    flags = subprocess.check_output(['llvm-config', '--cxxflags', '--ldflags', '--libs', 'core', 'irreader',
                                     '--system-libs'], text=True)
    subprocess.run(['clang++', Path(__file__).with_suffix('.cpp'), '-o', binary, *shlex.split(flags)], check=True)
    return binary


def audit(binary, vk=NVN / 'nvn_vk.c'):
    for mode in ('production', 'checks'):
        flags = [flag for flag in FLAGS if flag != '-DRL_CHECKS']
        if mode == 'checks':
            flags.append('-DRL_CHECKS')
        modules = []
        for index, unit in enumerate(UNITS):
            path = binary.parent / f'{index}.bc'
            ir = subprocess.check_output(['clang', *flags, '-O0', '-g0', '-Xclang', '-disable-O0-optnone',
                                          vk if index == 0 else NVN / unit, '-o', '-'], cwd=ROOT)
            subprocess.run(['opt', '-passes=mem2reg', '-o', path], input=ir, check=True)
            modules.append(path)
        print(mode, flush=True)
        result = subprocess.run([binary, *modules], stderr=subprocess.PIPE, text=True)
        if result.returncode:
            raise ValueError(f'{mode}: {result.stderr.strip() or result.returncode}')


if __name__ == '__main__':
    try:
        with TemporaryDirectory() as tmp:
            audit(build(tmp))
    except ValueError as error:
        sys.exit(str(error))
