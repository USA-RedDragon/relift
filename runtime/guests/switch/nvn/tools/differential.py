#!/usr/bin/env python3
"""Compare real NVN replays on a headless Vulkan device, never a model of the merge."""
import argparse
import os
import re
import struct
from tempfile import TemporaryDirectory
from pathlib import Path
import subprocess
import sys

BUILD = Path(sys.argv[1]).resolve()
ENV = os.environ.copy()
ENV.pop('RELIFT_NVN_SYNC', None)
ENV.setdefault('VK_DRIVER_FILES', '/usr/share/vulkan/icd.d/lvp_icd.json')
ENV.update(RELIFT_VIDEO='headless', RELIFT_AUDIO='null', RELIFT_VK_REQUIRE='1', LP_NUM_THREADS='1',
           RELIFT_WARM_THREADS='1', MESA_SHADER_CACHE_DISABLE='true', RELIFT_NVN_CHUNK_MS='0')


def run(name, *, vk=False, sync=False, **extra):
    env = dict(ENV, RELIFT_TEST_ONE=name, **extra)
    if sync:
        env['RELIFT_NVN_SYNC'] = '1'
    return subprocess.run([BUILD / ('switch_vk_tests' if vk else 'switch_tests')], env=env,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)


def regressions():
    # Keep these independent: the old merge stopped the scheduler on the first one.
    failures = []
    for case, name in [
        ('indexed', 'nvn_indexed_multidraw_on_the_worker_matches_serial_pixels'),
        ('payload', 'nvn_array_multidraw_on_the_worker_matches_serial_pixels'),
        ('chunk', 'nvn_a_chunk_due_inside_a_replay_range_is_split_at_the_ranges_end'),
        ('sync', 'nvn_replay_ranges_prepared_on_a_worker_thread_make_the_calls_of_the_ranges_in_place'),
        ('bank', 'nvn_range_copies_of_a_queues_state_own_their_host_bank_buffers'),
    ]:
        result = run(name, sync=case == 'sync')
        if result.returncode:
            failures.append(case)
            print(result.stdout.decode(errors='replace'))
        print(case, result.returncode, flush=True)
        for counts in re.findall(rb'mode=1 attempts=\d+ joins=\d+', result.stdout):
            print(case, counts.decode(), flush=True)
    if failures:
        raise SystemExit('differential regressions: ' + ', '.join(failures))


ROW = struct.Struct('<IIII256s512s7I')
SCENARIOS = ('predicate', 'indexed-count', 'shared-queues', 'feedback', 'pools', 'uniform', 'nested', 'events')
MAGIC = b'NVN_DIFF_STREAM!'


def records(raw):
    off = 0
    while off < len(raw):
        if raw.startswith(MAGIC, off):
            index, = struct.unpack_from('<I', raw, off + len(MAGIC))
            yield -1, index
            off += len(MAGIC) + 4
        else:
            op, n = struct.unpack_from('<II', raw, off)
            off += 8
            if n > len(raw) - off:
                raise ValueError('truncated Vulkan record')
            yield op, raw[off:off+n]
            off += n


def first_difference(a, b):
    from itertools import zip_longest
    index = None
    for pos, (x, y) in enumerate(zip_longest(records(a), records(b))):
        if x != y:
            return index, f'Vulkan record {pos}: {str(x)[:140]} != {str(y)[:140]}'
        if x[0] == -1:
            index = x[1]
    raise ValueError('different trace bytes without a different record')


def pair(root, seed, first, count, sync, mask, dump=False, scenario=0, completion=0xffffffff):
    traces, outputs = [], []
    for worker in (0, 1):
        trace, mem = root / 'calls', root / 'memory'
        trace.unlink(missing_ok=True)
        mem.unlink(missing_ok=True)
        result = run('nvn_random_streams', sync=sync, NVN_RANDOM_WORKER=str(worker),
                     NVN_RANDOM_COMPLETION_AT=str(completion), NVN_RANDOM_SCENARIO=str(scenario),
                     NVN_RANDOM_FIRST=str(first), NVN_RANDOM_COUNT=str(count), NVN_RANDOM_SEED=str(seed),
                     NVN_RANDOM_MASK=str(mask), NVN_RANDOM_DUMP=str(int(dump)),
                     NVN_RANDOM_OUT=str(mem), NVN_DIFF_TRACE=str(trace), RELIFT_NVN_SLOTS='2')
        if dump or result.returncode:
            print(result.stdout.decode(errors='replace'), file=sys.stderr)
        if result.returncode:
            index = first + (mem.stat().st_size // ROW.size if mem.exists() else 0)
            return min(index, first + count - 1), f'exit {result.returncode} worker={worker}', None
        data = mem.read_bytes()
        if len(data) != count * ROW.size:
            raise ValueError('missing guest readbacks')
        outputs.append(list(ROW.iter_unpack(data)))
        raw = trace.read_bytes()
        if not raw.startswith(MAGIC):
            raise ValueError('missing trace')
        traces.append(raw)
    attempts = joins = splits = 0
    target_attempts = target_joins = alias_sync = capture_refusals = 0
    for i, (a, b) in enumerate(zip(*outputs), first):
        if a[-1] != scenario or b[-1] != scenario:
            raise ValueError(f'missing scenario {scenario} at {i}')
        if a[0] != i or b[0] != i or a[1] or a[2] or (sync and (b[1] or b[2])):
            return i, f'policy {a[:4]} {b[:4]}', None
        target, tried, joined, alias, capture, serial = b[6:12]
        if a[6] != target or a[10] != capture or any((a[7], a[8], a[9], a[11])):
            return i, 'inconsistent serial positions', None
        if scenario:
            if (target <= 1 << 9 or target.bit_count() != 1 or joined & ~tried or alias & ~tried or
                    bool(tried) != bool(b[1]) or bool(joined) != bool(b[2])):
                return i, f'inconsistent worker positions {b[6:]}', None
            if ENV.get('NVN_RANDOM_PREFIX_ONLY') and (joined | tried) & ~(1 << 9):
                return i, 'prefix range includes another command', None
            target_attempts += bool(tried & target)
            target_joins += bool(joined & target)
            # Require a named refusal on the original, load-preserving path,
            # not a refusal on an unrelated draw or on the full-clear variant.
            if not i & 8:
                alias_sync += bool(alias & target)
            capture_refusals += bool(serial & capture)
        attempts += b[1]
        joins += b[2]
        splits += b[3]
        for j, key in enumerate(('chunk splits', 'guest bytes', 'pixels'), 3):
            if a[j] != b[j]:
                return i, f'{key} {a[j]!r} != {b[j]!r}', None
    if traces[0] != traces[1]:
        i, why = first_difference(*traces)
        return i, why, None
    stats = (attempts, joins, splits)
    if scenario:
        stats += (target_attempts, target_joins, alias_sync, capture_refusals)
    return None, None, stats


def scenario_gate(root, args):
    # Separate batches: attempts on the unrestricted random tail cannot pay
    # for a scenario that never reached the speculative recorder.
    for number, name in enumerate(SCENARIOS, 1):
        if args.scenario and name != args.scenario:
            continue
        sync = args.sync or 0
        at, why, stats = pair(root, args.seed, 0, 64, sync, 0xffff, scenario=number)
        if why:
            raise SystemExit(f'{name} at {at}: {why}; --scenario {name} --seed {args.seed:#x} --sync {sync}')
        _, joins, _, tried, accepted, alias, capture = stats
        print('scenario', name, 'sync', sync, 'attempts/joins/splits', stats[:3],
              'target attempts/joins/alias-sync/capture-owner', stats[3:], flush=True)
        if ENV.get('NVN_RANDOM_PREFIX_ONLY') and not joins:
            raise SystemExit(f'{name}: missing prefix join')
        if not sync and (not tried or (not args.forced and not accepted)):
            raise SystemExit(f'{name}: vacuous worker coverage')
        if not sync and not args.forced and name in ('nested', 'events') and not alias:
            raise SystemExit(f'{name}: missing pending image alias refusal')
        if not sync and name == 'feedback' and not capture:
            raise SystemExit(f'{name}: capture must stay on the owner')
        if args.forced and joins:
            raise SystemExit(f'{name}: forced refusal joined work')


def prefix_control():
    # Run the actual gate with the reviewer's mutation. A mismatch, crash or
    # missing prefix is not evidence that the coverage assertion works.
    escaped = []
    for name in SCENARIOS:
        result = subprocess.run([sys.executable, __file__, str(BUILD), '--scenario', name, '--sync', '0'],
                                env=dict(ENV, NVN_RANDOM_PREFIX_ONLY='1'), capture_output=True, text=True)
        if result.returncode == 0:
            escaped.append(name)
        elif result.stderr.strip() != f'{name}: vacuous worker coverage':
            raise SystemExit(f'{name}: unexpected prefix-only failure: {result.stdout} {result.stderr}')
    if escaped:
        raise SystemExit('prefix-only escaped: ' + ', '.join(escaped))
    print('prefix-only rejected:', ', '.join(SCENARIOS), flush=True)


def random_gate(root, args):
    # Regression minimized from the default seed: after two warming streams,
    # an indirect draw first uses a virgin pool slot in the middle of the range.
    if args.count >= 10000:
        at, why, _ = pair(root, 0x4e564e31, 9500, 3, False, 0x8000)
        if why:
            raise SystemExit(f'pool descriptor insertion at {at}: {why}')
        # Two adjacent render-enable stores are a packet on the owner. The
        # indirect draw after them must not start a new occlusion query.
        at, why, _ = pair(root, 0x4e564e31, 46, 1, False, 0x2e28)
        if why:
            raise SystemExit(f'packet query continuity at {at}: {why}')
        # A recorder-side pool allocation must not separate producer barriers.
        at, why, _ = pair(root, 0x4e564e31, 3250, 3, False, 0xffef)
        if why:
            raise SystemExit(f'recorder barrier continuity at {at}: {why}')
        if not args.forced and not args.sync:
            # Complete the in-flight reset after the worker snapshot. The
            # fixture also requires the range to join, not fall back.
            at, why, _ = pair(root, 0x6d3117b9, 1000, 250, False, 0xffff, completion=1163)
            if why:
                raise SystemExit(f'counter completion at {at}: {why}')
            print('counter completion after snapshot: matched 1163', flush=True)
    total = [0, 0, 0]
    for start in range(0, args.count, 250):
        n = min(250, args.count - start)
        sync = args.sync if args.sync is not None else (start // 250) % 2
        first = args.first + start
        index, why, stats = pair(root, args.seed, first, n, sync, args.mask)
        if why:
            print(f'seed={args.seed:#x} first={first} index={index} sync={sync}: {why}', flush=True)
            if index is None:
                raise SystemExit('mismatch before the stream')
            # Prefer a standalone reproducer, retaining the warming prefix if needed.
            kind = why.split()[0]
            def fails(begin, mask):
                at, reason, _ = pair(root, args.seed, begin, index - begin + 1, sync, mask)
                return at == index and reason and reason.split()[0] == kind
            mask = args.mask
            if fails(index, mask):
                first = index
            if not fails(first, mask):
                raise SystemExit('unreproducible divergence; original stream failed')
            while True:
                for bit in range(16):
                    cut = mask & ~(1 << bit)
                    if cut != mask and fails(first, cut):
                        mask = cut
                        break
                else:
                    break
            size = index - first + 1
            repro = (f'--random --seed {args.seed:#x} --first {first} --count {size} '
                     f'--sync {int(sync)} --mask {mask:#x}')
            print('minimized regression:', repro, flush=True)
            pair(root, args.seed, first, size, sync, mask, True)
            raise SystemExit(1)
        total = [x + y for x, y in zip(total, stats)]
        print('matched', first, n, 'sync', sync, 'attempts/joins/splits', stats, flush=True)
    if args.forced and total[1]:
        raise SystemExit('forced refusal joined work')
    if args.count >= 10000 and (not total[2] or (args.sync != 1 and
            (not total[0] or (not args.forced and not total[1])))):
        raise SystemExit('vacuous differential run')
    print('random streams', args.count, 'sync', args.sync, 'attempts/joins/splits', total)


def fixtures(root):
    # Enumerate the linked test registry, not a manually maintained subset.
    failed = []
    total = traced = readbacks = 0
    switch = Path(__file__).resolve().parents[2]
    declared = {name for src in switch.rglob('test_nvn*.c')
                for name in re.findall(r'^TEST\((\w+)\)', src.read_text(), re.M)}
    linked = set()
    for vk in (False, True):
        exe = BUILD / ('switch_vk_tests' if vk else 'switch_tests')
        symbols = set(re.findall(r'^[0-9a-f]+ [tT] (\w+)$',
                                 subprocess.check_output(['nm', str(exe)], text=True), re.M))
        # nvn_snapshot_register installs the profiler, not a test.
        names = {name for name in symbols if name + '_register' in symbols and
                 (name.startswith('nvn_') or name in declared) and
                 name != 'nvn_snapshot'}
        linked.update(names)
        if not names:
            raise ValueError('no NVN fixture symbols in ' + str(exe))
        for name in sorted(set(names) - {'nvn_random_streams'}):
            total += 1
            values, memory = [], []
            for worker in (0, 1):
                path = root / 'fixture'
                path.unlink(missing_ok=True)
                snapshot = root / 'pools'
                snapshot.unlink(missing_ok=True)
                env = dict(NVN_FIXTURE_WORKER=str(worker), NVN_FIXTURE_TRACE=str(path),
                           NVN_FIXTURE_MEMORY=str(snapshot))
                # Only the concurrent producer fixture needs fixed slot rotation;
                # the slot-growth fixtures explicitly exercise a larger ring.
                if name == 'nvn_render_thread_submits_of_two_threads_wait_on_the_device_only_on_the_render_thread':
                    env['RELIFT_NVN_SLOTS'] = '2'
                if name == 'nvn_an_image_of_a_removed_pool_is_freed_after_its_last_batch':
                    env['RELIFT_NVN_IMAGE_MEMO'] = '1'
                result = run(name, vk=vk, **env)
                if result.returncode:
                    print(name, worker, result.returncode, result.stdout[-900:].decode(errors='replace'), flush=True)
                    failed.append(name)
                values.append(path.read_bytes() if path.exists() else b'')
                memory.append(snapshot.read_bytes() if snapshot.exists() else b'')
            readbacks += bool(memory[0])
            if memory[0] != memory[1]:
                offset = next((i for i, (a, b) in enumerate(zip(*memory)) if a != b), None)
                print('guest mismatch', name, offset, list(map(len, memory)), flush=True)
                failed.append(name)
            traced += bool(values[0])
            if values[0] != values[1]:
                print('mismatch', name, first_difference(*values), flush=True)
                failed.append(name)
            if total % 50 == 0:
                print('fixtures completed', total, 'traces', traced, flush=True)
    print('NVN fixture pairs', total, 'with recorded Vulkan calls', traced, 'pool readbacks', readbacks, flush=True)
    # Five tests require the optional Rust shader translator. Check that
    # they are either all linked or all absent in a translator-free build.
    xlate = (switch / 'tests/test_nvn_xlate.c').read_text().rsplit('#ifdef RL_NVN_XLATE', 1)[1]
    optional = set(re.findall(r'^TEST\((\w+)\)', xlate, re.M))
    if not linked & optional:
        declared -= optional
    if declared - linked:
        raise ValueError(f'NVN fixtures missing from build: {sorted(declared - linked)}')
    if failed or not traced or not readbacks:
        raise SystemExit('failed fixtures: ' + ', '.join(sorted(set(failed))))


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('build')
    parser.add_argument('--scenario', choices=SCENARIOS)
    parser.add_argument('--random', action='store_true')
    parser.add_argument('--fixtures', action='store_true')
    parser.add_argument('--forced', action='store_true')
    parser.add_argument('--sync', type=int, choices=(0, 1))
    parser.add_argument('--first', type=int, default=0)
    parser.add_argument('--count', type=int, default=10000)
    parser.add_argument('--mask', type=lambda s: int(s, 0), default=0xffff)
    parser.add_argument('--seed', type=lambda s: int(s, 0), default=0x4e564e31)
    args = parser.parse_args()
    with TemporaryDirectory(dir=ENV['TMPDIR']) as folder:
        root = Path(folder).resolve()
        if args.scenario:
            scenario_gate(root, args)
            sys.exit(0)
        if not args.random:
            regressions()
            fixtures(root)
        if not args.fixtures:
            if args.count >= 10000:
                scenario_gate(root, args)
                if not args.forced and not args.sync:
                    prefix_control()
            random_gate(root, args)