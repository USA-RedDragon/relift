#!/usr/bin/env python3
"""Fail closed over real, macro-expanded commit code (including internal calls)."""
import re
import subprocess
import sys
from check_spec import NVN, ROOT, FLAGS, DEF

# No inferred 'safe' void externs. Only memory moves and reviewed pure reads.
PURE = {'arena_mask', 'strlen', 'strncmp', 'rl_frame_count', 'nvn_vk_flush_epoch', 'nvn_vk_submitted'}
UNITS = ['nvn_vk.c', 'nvn_counters.c', 'nvn_rec.c', 'nvn_texset.c', 'nvn_stats.c', '../../../core/frame.c']


def audit():
    db, external = {}, {}
    for unit in UNITS:
        ir = subprocess.check_output(['clang', *FLAGS, '-O0', '-g0', str(NVN / unit), '-o', '-'], cwd=ROOT, text=True)
        for m in DEF.finditer(ir):
            db[unit, m[1]] = m[0]
            if 'internal ' not in m[0].partition('@')[0]:
                external[m[1]] = unit
    body = db['nvn_vk.c', 'par_try']
    # par_publish must dominate the success return and be the final call. No
    # error checks, branch back to fallback or second publication after it.
    suffix = body.partition('@par_publish(')[2]
    if not suffix or re.search(r'(?<![%@])\b(call|invoke|callbr)\b', suffix):
        raise ValueError('par_try: missing terminal publication or call after publication')
    source = (NVN / 'nvn_vk.c').read_text()
    if not re.search(r'\n    par_publish\([^;]+;\s*return PAR_ACCEPTED;\s*}', source):
        raise ValueError('par_try: publication must return success unconditionally')
    seen, todo = set(), [('nvn_vk.c', 'par_publish')]
    while todo:
        unit, name = todo.pop()
        if (unit, name) in seen:
            continue
        seen.add((unit, name))
        body = db[unit, name]
        for line in body.splitlines():
            if not re.search(r'(?<![%@])\b(call|invoke|callbr)\b', line):
                continue
            match = re.search(r'(?<![%@])\bcall ([^@%]*)@([\w.$]+)\(', line)
            if not match:
                raise ValueError(f'{unit}:{name}: indirect or unknown call {line}')
            typ, callee = match.groups()
            print(f'{unit}:{name} -> {typ.strip()} {callee}')
            if callee.startswith(('llvm.cttz.', 'llvm.memcpy.', 'llvm.memmove.', 'llvm.memset.', 'llvm.threadlocal.address.')):
                continue
            if callee not in PURE and not typ.rstrip().endswith('void'):
                raise ValueError(f'{name}: potentially fallible {callee}')
            if (unit, callee) in db:
                todo.append((unit, callee))
            elif callee in external:
                todo.append((external[callee], callee))
            elif callee not in {'strlen', 'strncmp'}:
                raise ValueError(f'{name}: unreviewed external {callee}')
    print('publication closure:', len(seen), 'functions')


if __name__ == '__main__':
    try:
        audit()
    except ValueError as error:
        sys.exit(str(error))
