import collections
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
CI = ROOT / 'scripts/ci'
SDK = 'main_ram_waits_for_the_other_cpus_stream_to_end_as_on_the_consoles'


def plan(cases, groups, sdk):
    jobs = {}
    remaining = 0
    for target, names in sorted(cases.items()):
        for index, name in enumerate(sorted(names)):
            if target == 'e2e_nds_timing' and name == sdk:
                continue
            if target.startswith('emit_x86') or target == 'emit_x64':
                job = 'emit'
            elif target == 'e2e_vita' and '_sample_' in name:
                job = 'vita'
            elif target in ('e2e_3ds_font', 'e2e_vita'):
                job = 'rest-2'
            elif target == 'e2e_rtcode' or (target == 'e2e_gc' and name == 'prebuilt::gamecube_links_a_pinned_flipper_archive_without_cargo'):
                job = 'rest-6'
            elif target == 'e2e_sms_wasi':
                job = 'rest-4'
            elif target == 'e2e_gba' and name in ('desktop_run_and_build_stage_runtime_notices', 'the_runtime_builds_with_dav1d'):
                job = 'rest-3'
            elif target == 'e2e_pgo' and name == 'default_zig_generates_and_uses_a_profile_with_the_managed_pair':
                job = 'rest-5'
            elif target == 'e2e_gb':
                job = f'gb-{index % 2 + 1}'
            else:
                job = groups[target]
                if job == 'rest':
                    job = f'rest-{remaining % 16 + 1}'
                    remaining += 1
            jobs.setdefault(job, {}).setdefault(target, []).append(name)
    return jobs


def inventory():
    rows = subprocess.check_output([CI / 'tests-relift-e2e.sh', 'linux-plan'], text=True, cwd=ROOT)
    groups = dict(line.split() for line in rows.splitlines())
    metadata = json.loads(subprocess.check_output(['cargo', 'metadata', '--no-deps', '--locked', '--format-version', '1'], cwd=ROOT))
    package = next(p for p in metadata['packages'] if p['name'] == 'relift')
    targets = sorted(t['name'] for t in package['targets'] if 'test' in t['kind'] and
                     (t['name'].startswith(('e2e', 'emit_x86')) or t['name'] == 'emit_x64') and
                     t['name'] not in ('e2e_orbis', 'e2e_linux'))
    if set(groups) != {t for t in targets if t.startswith('e2e')}:
        raise SystemExit('E2E selection differs from Cargo targets')
    return groups, targets


def binaries(folder, targets):
    for target in ['relift', *targets]:
        file = folder / target
        if not file.is_file() or not file.stat().st_size or not os.access(file, os.X_OK):
            raise SystemExit(f'missing, empty or non-executable harness file: {file}')


def listed(folder, groups, targets):
    binaries(folder, targets)
    cases = {}
    for target in targets:
        output = subprocess.check_output([folder / target, '--list', '--format', 'terse'], cwd=ROOT / 'relift', text=True)
        names = [line.removesuffix(': test') for line in output.splitlines() if line.endswith(': test')]
        if not names or len(names) != len(set(names)):
            raise SystemExit(f'{target}: empty or duplicate libtest inventory')
        cases[target] = names
    jobs = plan(cases, groups, SDK)
    expected = collections.Counter((target, name) for target in targets for name in cases[target])
    actual = collections.Counter((target, name) for job in jobs.values() for target, names in job.items() for name in names)
    actual['e2e_nds_timing', SDK] += 1
    workflow = (ROOT / '.github/workflows/ci.yaml').read_text().split('\n  tests-relift-e2e:\n', 1)[1].split('\n    steps:', 1)[0]
    matrix = re.search(r'part: \[([^]]+)\]', workflow)[1].split(', ')
    if expected != actual or collections.Counter([*matrix, 'vita', 'emit']) != collections.Counter(jobs.keys()):
        raise SystemExit('test partitions differ from libtest inventory or workflow matrix')
    print(f'{len(targets)} targets, {sum(actual.values())} tests including SDK arbitration, {len(jobs)} jobs', flush=True)
    return jobs


def build(folder, groups, targets):
    folder.mkdir()
    args = ['cargo', 'test', '--locked', '-p', 'relift', '--no-run', '--timings', '--message-format=json-render-diagnostics']
    for target in targets:
        args.extend(['--test', target])
    result = subprocess.check_output(args, cwd=ROOT, text=True)
    for line in result.splitlines():
        item = json.loads(line)
        if item.get('executable') and item['target']['name'] in targets:
            shutil.copy2(item['executable'], folder / item['target']['name'])
    target_dir = Path(os.environ.get('CARGO_TARGET_DIR', ROOT / 'target')).resolve()
    shutil.copy2(target_dir / 'debug/relift', folder / 'relift')
    listed(folder, groups, targets)
    subprocess.run(['bash', CI / 'ci-bundle.sh', 'pack', folder, 'relift', *targets], check=True)


def verify(target, names, text):
    tools = {
        ('emit_x86_tso', 'litmus_c'): 'needs RELIFT_LITMUS_FUNCS and RELIFT_LITMUS_OUT',
        ('e2e_mods', 'alternatives_in_a_hot_loop_cost'): 'a measurement, not a check',
    }
    outcomes = []
    for name, status, reason in re.findall(r'^test (\S+)(?: - should panic)? \.\.\. (ok|ignored)(?:, (.*))?$', text, re.M):
        if status == 'ignored' and tools.get((target, name)) != reason:
            raise SystemExit(f'{target}: unexpected ignored test {name}: {reason}')
        outcomes.append(name)
    if sorted(outcomes) != sorted(names):
        raise SystemExit(f'{target}: libtest did not report the selected tests')


def run(folder, job, jobs):
    target_dir = Path(os.environ.get('CARGO_TARGET_DIR', ROOT / 'target')).resolve()
    (target_dir / 'debug').mkdir(parents=True, exist_ok=True)
    (target_dir / 'tmp').mkdir(exist_ok=True)
    shutil.copy2(folder / 'relift', target_dir / 'debug/relift')
    failures = []
    for target, names in jobs[job].items():
        env = dict(os.environ, RELIFT_TEST_BIN=str(folder / 'relift'), RELIFT_TEST_TMP=str(target_dir / 'tmp'))
        modes = [False, True] if target in ('e2e', 'e2e_eh', 'e2e_ret', 'e2e_hotload') else [False]
        for trampoline in modes:
            if trampoline:
                env['RELIFT_EMIT_TRAMPOLINE'] = 'true'
            print(f'{target}: {len(names)} tests; trampoline={trampoline}', flush=True)
            try:
                result = subprocess.run([folder / target, '--exact', *names], env=env, cwd=ROOT / 'relift', stdout=subprocess.PIPE, text=True)
                print(result.stdout, end='', flush=True)
                result.check_returncode()
                verify(target, names, result.stdout)
            except (OSError, subprocess.CalledProcessError, SystemExit) as error:
                failures.append(f'{target} (trampoline={trampoline}): {error}')
    if failures:
        raise SystemExit('Failed targets:\n' + '\n'.join(failures))


def main(job):
    folder = Path(os.environ['RELIFT_HARNESS_DIR']).resolve()
    groups, targets = inventory()
    os.environ['CI_BUNDLE_WORKSPACE'] = str(ROOT)
    if job == 'build':
        build(folder, groups, targets)
        return
    subprocess.run(['bash', CI / 'ci-bundle.sh', 'unpack', folder, 'relift', *targets], check=True)
    run(folder, job, listed(folder, groups, targets))


if __name__ == '__main__':
    main(sys.argv[1])
