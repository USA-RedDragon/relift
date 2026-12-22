#!/usr/bin/env python3
import argparse
import re
import sys
from pathlib import Path

from vk_skip_flow import Audit, pairs
from vk_skip_sources import Sources


DIRECT_SKIP = ('"RELIFT_XLATE_KAT', '"on-demand mirror host support"')


def policy(words, lines):
    match = pairs(words)
    for i, word in enumerate(words[:-2]):
        if words[i + 1] != '(' or i + 1 not in match:
            continue
        end = match[i + 1]
        args = words[i + 2:end]
        if word == 't_skip' and not any(a.startswith(DIRECT_SKIP) for a in args):
            yield lines[i], 'device features must use the probe-backed skip call'

        if word == 'if' and any('vkEnumerate' in a for a in args):
            start = end + 1
            stop = match.get(start, start)
            while stop < len(words) and words[stop] not in (';', '}'):
                stop += 1
            if any(words[j:j + 3] == ('return', 'false', ';') for j in range(start, stop + 1)):
                yield lines[i], 'check the operation before reporting feature absence'


def audit(source):
    for unit in Sources((None,), text=source).units(None):
        yield from policy(unit.words, unit.locations)
        yield from Audit((unit,)).run()


def main():
    parser = argparse.ArgumentParser(description="Check that Switch test outcomes use the runner.")
    parser.add_argument('files', type=Path, nargs='*', help='test translation units (default: Switch test tree)')
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    runtime = root.parents[1]
    files = tuple(dict.fromkeys(path.resolve() for path in (args.files or sorted(root.glob('**/tests/*.c')))))

    include_dirs = tuple(runtime / name for name in (
        'core/include', 'core', 'cpus/arm64/include', 'cpus/arm64', 'guests/switch', 'gpuapi/vk',
        'guests/switch/vk', 'gpuapi/vk/gen', 'guests/switch/nvn', 'third_party/zstd', 'core/tests',
        'guests/switch/tests', '../gpus/xlate/include'))
    sources = Sources(files, include_dirs, runtime.parent)
    failed, audit_all, findings = False, Audit(), set()
    for path in files:
        try:
            for entry in sources.units(path):
                findings.update(policy(entry.words, entry.locations))
                audit_all.add_unit(entry)
        except (OSError, ValueError, IndexError, KeyError, RecursionError) as exc:
            print(f'{path}: cannot read C test: {exc}', file=sys.stderr)
            failed = True
    try:
        findings.update(audit_all.run())
    except (ValueError, IndexError, KeyError, RecursionError) as exc:
        print(f'cannot analyze C test control flow: {exc}', file=sys.stderr)
        failed = True
    for (path, line), message in sorted(findings):
        print(f'{path}:{line}: {message}', file=sys.stderr)
        failed = True
    return int(failed)


if __name__ == '__main__':
    sys.exit(main())