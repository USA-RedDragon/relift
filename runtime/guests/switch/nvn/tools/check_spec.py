#!/usr/bin/env python3
"""Audit the speculative NVN command closure using the project's pinned Zig.

Compile for x86-64 Linux with Zig's glibc 2.39 headers, not the host sysroot.
After specialization run bundled clang's default<O1> LLVM pipeline twice with
inlining disabled. The first folds owner calls; the second promotes now-local
spills and propagates constant arguments through the remaining worker paths.

Compile the actual translation units, including macro expansions and inline helpers.
Specialize the IR to the worker contract and fold dead owner branches before
walking calls. Never infer safety just from the presence of a guard: stores
before it and owner paths which forgot to return remain reachable.
"""
from pathlib import Path
import re
import subprocess
import sys
import hashlib

NVN = Path(__file__).resolve().parents[1]
ROOT = NVN.parents[2]
FLAGS = "-std=c11 -D_GNU_SOURCE -D_DARWIN_C_SOURCE -DRL_BUILDING_RUNTIME -DRL_CHECKS -Icore/include -Icore -Icpus/arm64/include -Icpus/arm64 -Iguests/switch -Igpuapi/vk -Iguests/switch/vk -Igpuapi/vk/gen -Iguests/switch/nvn -Ithird_party/zstd -O1 -fno-inline -fno-discard-value-names -gline-tables-only -S -emit-llvm -mcx16".split()
ID = r'[-.$\w]+'
VAR = r'[%@]' + ID
TLS = {'rc_cur', 't_seg', 't_log', 't_cc', 'nvn_range_read_guard'}


# Non-replay APIs: synchronization, allocation, diagnostics, queries, pure
# helpers. Destination buffers and lock identities are part of the caller seal.
EXTERNAL = set("""
abort bcmp calloc clock_gettime fmodf fprintf free getenv malloc pthread_mutex_lock
pthread_mutex_unlock pthread_rwlock_rdlock pthread_rwlock_unlock qsort realloc
snprintf strcmp strcspn strlen strncmp strncpy
""".split())


def specialize(m):
    body = m[0]
    known = set()
    out = []
    for line in body.splitlines():
        lhs, _, rhs = line.strip().partition(' = ')
        if 'call ' in rhs and re.search(r'@(nvn_vk_range_worker|nvn_spec_guard)\(', rhs):
            line = f'  {lhs} = or i1 true, false'
        if '@llvm.threadlocal.address' in rhs and rhs.split('@')[-1].split(')')[0] in TLS:
            known.add(lhs)
        if 'load ptr,' in rhs and rhs.split(',')[1].split()[-1] in known:
            line += ', !nonnull !{}'
        if '@take(' in rhs and 'call fastcc ptr @take(' in rhs:
            # The segment always returns its payload or the allocated spill area.
            line = line.replace('call fastcc ptr @take(', 'call fastcc nonnull ptr @take(')
        out.append(line)
    return '\n'.join(out)


DEF = re.compile(r'^define [^\n]+?@(' + ID + r')\([^\n]+\n.*?^}', re.M | re.S)


def compile_ir(path):
    from tempfile import TemporaryDirectory

    with TemporaryDirectory() as tmp:
        output = Path(tmp) / 'unit.ll'
        subprocess.run(['zig', 'cc', '-target', 'x86_64-linux-gnu.2.39', '-fno-sanitize=all',
                        '-Wno-unused-command-line-argument', *FLAGS, str(path), '-o', output],
                       cwd=ROOT, check=True)
        ir = DEF.sub(specialize, output.read_text())
    for _ in range(2):
        ir = subprocess.check_output(['zig', '-cc1', '-triple', 'x86_64-unknown-linux5.10.0-gnu2.39.0',
                                      '-x', 'ir', '-O1', '-fno-inline', '-emit-llvm', '-o', '-', '-'],
                                     input=ir, text=True)
    return ir


def scan(path, ir):
    locs = dict(re.findall(r'^!(\d+) = !DILocation\(line: (\d+)', ir, re.M))
    tls = set(re.findall(r'^(@[\w.$]+) = .*?thread_local ', ir, re.M))
    for m in DEF.finditer(ir):
        fn = m[1]
        calls, writes = set(), set()
        bases = {}
        targets = {}
        for line in m[0].splitlines():
            lhs, _, rhs = line.strip().partition(' = ')
            loc = locs.get(line.partition('!dbg !')[2].split(',')[0], '?')
            if rhs.startswith('alloca '):
                bases[lhs] = 'stack'
            if rhs.startswith('getelementptr '):
                ptr = re.search(r', ptr (' + VAR + ')', rhs)
                if ptr:
                    bases[lhs] = bases.get(ptr[1], ptr[1])
            if re.search(r'(?<!%)\bcall ', line):
                target = re.search(r'\bcall .*?(' + VAR + r')\(', line)
                if target and target[1].startswith('@llvm.threadlocal.address'):
                    bases[lhs] = 'tls'
                elif target and target[1].startswith('@llvm.'):
                    pass
                elif target and target[1].startswith('@'):
                    callee = target[1][1:]
                    calls.add(callee)
                    if callee == 'nvn_vk_fn':
                        cmd = re.search(r'@nvn_vk_fn\(i32 (?:noundef )?(\d+)\)', line)
                        if cmd:
                            targets[lhs] = int(cmd[1])
                    if callee in ('nvn_vk_stage', 'qsort', 'pthread_once'):
                        callbacks = re.findall(r'ptr [^,()]*@([\w.$]+)', line)
                        callbacks = callbacks[:1] if callee == 'nvn_vk_stage' else callbacks[-1:]
                        if not callbacks:
                            writes.add(('indirect', loc, callee))
                        calls.update(callbacks)
                elif (path == ROOT / 'core/datacheck.c' and fn in
                      ('__get_cpuid', '__get_cpuid_count', '__get_cpuid_max')
                      and ' asm ' in line and r'\0A  cpuid\0A' in line):
                    # Register-only CPU capability query. The reviewed IR
                    # digest pins the exact assembly and operand constraints.
                    pass
                elif target and target[1] in targets:
                    calls.add('thunk:' + str(targets[target[1]]))
                elif target and fn == 'nvn_vk_stage' and target[1] == '%stage':
                    pass  # every caller above contributes its callback
                elif target and fn == 'nvn_worker_read':
                    calls.add('read:worker_read_safe')
                else:
                    writes.add(('indirect', loc, '?'))
            if re.search(r'^  store |\b(?:atomicrmw|cmpxchg) |@llvm.mem(?:cpy|move|set)', line):
                if line.startswith('  store '):
                    dst = line.rsplit(', ptr ', 1)[-1]
                elif '@llvm.mem' in line:
                    dst = line.split('(ptr ', 1)[-1].split(', ', 1)[0]
                else:
                    dst = line.split(' ptr ', 1)[-1]
                v = re.search(VAR, dst)
                base = bases.get(v[0], v[0]) if v else '?'
                if base in tls or base in ('tls', 'stack'):
                    continue
                writes.add(('global' if base.startswith('@') else 'pointer', loc, base))
        # Pointer provenance crosses translation units (e.g. a Vk descriptor
        # passed to a writer). A review must cover callers too, not merely the
        # instruction that stores. Keep the complete worker-side SSA including
        # operands, GEP offsets, branches, and callback arguments. Ignore only
        # debug/metadata numbering, comments, attribute-group numbering.
        code = re.sub(r', ![\w.]+ !\d+| !dbg !\d+| #\d+|;[^\n]*', '', m[0])
        digest = hashlib.sha256(code.encode()).hexdigest()
        yield fn, calls, writes, digest


def main():
    zig = subprocess.check_output(['zig', 'version'], text=True).strip()
    clang = subprocess.check_output(['zig', 'cc', '--version'], text=True).splitlines()[0]
    if (zig, clang) != ('0.17.1', 'clang version 22.1.8'):
        sys.exit(f'NVN worker audit requires Zig 0.17.1 with clang 22.1.8; got Zig {zig}, {clang}')
    db = {}
    # Pinned reviewed closure: a changed pointer recipient or caller needs
    # review even if it still has the same number of stores. No update mode.
    ledger = Path(__file__).with_suffix('.review')
    reviewed = {}
    for row in ledger.read_text().splitlines() if ledger.exists() else ():
        if row and not row.startswith('#'):
            file, name, digest = row.split()
            reviewed[file, name] = digest
    failures = []
    # Compile every project dependency; an edge to a new translation unit
    # stays unresolved (and fails) until that unit and its callees are reviewed.
    units = sorted(NVN.glob('nvn_*.c'))
    units.extend(ROOT / 'core' / name for name in ('log.c', 'datacheck.c', 'progconst.c', 'mods.c', 'report.c'))
    byname = {}
    for file in units:
        label = file.name if file.parent == NVN else str(file.relative_to(ROOT))
        ir = compile_ir(file)
        if file.name == 'nvn_rec.c':
            table = next(line for line in ir.splitlines() if line.startswith('@nvn_rec_thunks = '))
            thunks = re.findall(r'ptr (null|@\w+)', table)
        for name, calls, writes, digest in scan(file, ir):
            db[label, name] = calls, writes, digest
        # A file-local definition cannot resolve a different unit's extern.
        for definition in DEF.finditer(ir):
            if not re.search(r'\b(internal|private)\b', definition[0].partition('@')[0]):
                name = definition[1]
                if name in byname:
                    raise ValueError(f'duplicate external definition: {name}')
                byname[name] = label, name
    seen = set()
    todo = [('nvn_vk.c', name) for name in ('par_job', 'nvn_spec_guard', 'nvn_vk_range_worker')]
    while todo:
        key = todo.pop()
        if key in seen:
            continue
        seen.add(key)
        file, fn = key
        calls, writes, digest = db[key]
        print('reach', file, fn, digest)
        if reviewed.get(key) != digest:
            failures.append(f'{file}:{fn}: unreviewed worker IR')
        for kind, line, base in sorted(writes):
            print(kind, file, fn, line, base)
            # par_job owns the mailbox exclusively between dispatch and
            # completion. Only the reviewed mailbox fields are permitted.
            mailbox = key == ('nvn_vk.c', 'par_job') and base == '@par'
            if kind == 'pointer' and reviewed.get(key) != digest:
                failures.append(f'{file}:{line}: {fn}: unreviewed pointer write {base}')
            if kind == 'indirect' or (kind == 'global' and not mailbox) or base == '?':
                failures.append(f'{file}:{line}: {fn}: unguarded {kind} {base}')
        for callee in sorted(calls):
            if callee.startswith('thunk:'):
                target = thunks[int(callee.split(':')[1])]
                if target == 'null':
                    failures.append(f'{file}:{fn}: no segment encoding for {callee}')
                    continue
                todo.append(('nvn_rec.c', target[1:]))
                continue
            if callee == 'read:worker_read_safe':
                todo.append(('nvn_vk.c', 'worker_read_safe'))
            elif (file, callee) in db:
                todo.append((file, callee))
            elif callee in byname:
                if byname[callee][0] == 'core/report.c' and (file, fn, callee) != ('nvn_rec.c', 'seg_fault', 'rl_emergency_report'):
                    failures.append(f'{file}:{fn}: unexpected worker report call {callee}')
                todo.append(byname[callee])
            else:
                print('external', file, fn, callee)
                if key == ('core/report.c', 'signal_file') and callee in {'open', 'write', 'close', 'getpid'}:
                    continue
                if callee not in EXTERNAL:
                    failures.append(f'{file}:{fn}: unknown external {callee}')
    if reviewed.keys() - seen:
        failures.append('obsolete review entries: ' + str(sorted(reviewed.keys() - seen)))
    print('reachable', len(seen))
    for reason in failures:
        print('FAIL', reason, file=sys.stderr)
    return int(bool(failures))


if __name__ == '__main__':
    sys.exit(main())
