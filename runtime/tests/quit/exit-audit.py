"""Inventory first-party raw exits. Optional BASE OVERLAY args support a sparse proof checkout."""
from collections import Counter
from pathlib import Path
import re
import subprocess
import sys

base, overlay = (tuple(map(Path, sys.argv[1:])) if sys.argv[1:]
                 else (Path(__file__).resolve().parents[3],) * 2)

config = {
    ('audio.c', 'open_timeout_ms'): 1,
    ('capture.c', 'rd_init'): 3,
    ('dispatch.c', 'force_misses'): 3,
    ('ffx.c', 'rl_ffx_dump_new'): 6,
    ('hud.c', 'rl_hud_set_shape'): 1,
    ('hwprofile.c', 'rl_hwprofile_device'): 1,
    ('log.c', 'env_u32'): 1,
    ('log.c', 'rl_config_load'): 2,
    ('offscreen.c', 'off_refresh_mhz'): 1,
    ('perf.c', 'perf_env'): 1,
    ('trigger.c', 'parse'): 4,
    ('vkacct.c', 'env_u32'): 1,
    ('ws_floor.c', 'rl_ws_floor_mb'): 1,
    ('ws_floor.c', 'rl_ws_floor_start'): 1,
}
checked = {
    ('guests/switch/nvn/nvn_vk.c', 'par_job'): 'NVN_SPEC_CHECK',
}
boundaries = {
    ('core/cartridge/services.c', 'rl_finish_exit'): 'exit((int)code)',
    ('core/cpucheck.c', 'reject_cpu'): '_exit(1)',
    ('core/fault.c', 'handler'): '_exit(RL_EXIT_SELF_WRITE)',
    ('core/fault_exit.h', 'rl_fault_fatal'): '_exit(status)',
    ('core/finish.c', 'hard_stop'): '_exit((int)a.code)',
    ('core/finish.c', 'rl_check_fail'): 'abort()',
    ('host/ios_sdl3.c', 'run'): 'exit(status)',
    ('host/wasm/menu_host.c', 'leave'): 'exit(0)',
}
required = {
    ('guests/gc/gxvk.c', 'rendezvous'): ('rl_fault_fatal', 1),
    ('guests/gc/gxvk.c', 'land_copy'): ('rl_signal_stop', 1),
    ('core/fault_exit.h', 'rl_fault_fatal'): ('rl_signal_file', 1),
    ('core/fault.c', 'handler'): ('rl_crash_signal_kind', 1),
    ('guests/linux/hostproc_posix.c', 'hio_exec'): ('rl_emergency_report', 2),
    ('core/wstamp.c', 'rl_wstamp_resolve'): ('rl_emergency_report', 1),
    ('guests/switch/nvn/nvn_obj.c', 'reader_enter'): ('rl_emergency_report', 1),
    ('guests/switch/nvn/nvn_rec.c', 'seg_fault'): ('rl_emergency_report', 1),
    ('guests/switch/nvn/nvn_vk.c', 'nvn_vk_rctx_adopt'): ('rl_emergency_report', 1),
    ('hosts/ps4/personality.c', 'rust_eh_personality'): ('rl_emergency_report', 1),
}
strip = re.compile(r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\[\s\S]|[^"\\])*"|\'(?:\\[\s\S]|[^\'\\])*\'')
raw = re.compile(r'\b(?:exit|_exit|_Exit|abort|quick_exit)\s*\(')
finalizing = re.compile(r'\b(?:rl_finish_exit|rl_process_exit|rl_finish_main|rl_stop|exit)\s*\(')
paths = set(subprocess.check_output(['git', '-C', base, 'ls-files', 'runtime'], text=True).splitlines())
expected = Counter({('core/' + file, fn): n for (file, fn), n in config.items()})
expected.update(checked.keys())
expected.update(boundaries.keys())
expected.update({key: n for key, (callee, n) in required.items() if callee == 'rl_emergency_report'})
counts = Counter()
failures = []
for name in sorted(paths):
    p = Path(name)
    if p.suffix not in ('.c', '.h', '.cpp', '.cc', '.inc', '.m', '.mm') or set(p.parts) & {'tests', 'devtests', 'third_party', 'tools', 'demo', 'assets'}:
        continue
    path = p.relative_to('runtime').as_posix()
    src = overlay / name if (overlay / name).is_file() else base / name
    text = src.read_text(errors='replace').replace('\\\n', '')
    keys = {key for key in expected.keys() | required.keys() if key[0] == path}
    if not keys and not raw.search(text):
        continue
    c = strip.sub(lambda m: '\n' * m[0].count('\n') + ' ', text)
    calls = {m.start() for m in raw.finditer(c)}
    for key in sorted(keys):
        fn = key[1]
        signature = r'(?=int\s+sig\b)' if key == ('core/fault.c', 'handler') else ''
        body = re.search(rf'^\S[^\n;{{}}]*\b{fn}\s*\({signature}[^;{{}}]*\)\s*\{{([^\n{{}}]*|.*?^)\}}$', c, re.M | re.S)
        if not body:
            failures.append(f'{name}:{fn}: missing boundary')
            continue
        if key in required:
            callee, n = required[key]
            if len(re.findall(rf'\b{callee}\s*\(', body[1])) != n or finalizing.search(body[1]):
                failures.append(f'{name}:{fn} must use {callee} ({n}) without finalizing')
        for start in sorted(calls.copy()):
            if not body.start(1) <= start < body.end(1):
                continue
            before = c[body.start(1):start]
            call = re.sub(r'\s+', '', c[start:c.find(';', start)])
            ok = False
            if key in boundaries:
                ok = call == boundaries[key]
                if fn == 'rl_check_fail':
                    ok = ok and re.fullmatch(r'\s*if\s*\(rl_report_stop\)\s*rl_report_stop\(NULL, kind, what, NULL, NULL, 0\);\s*else\s*standalone_stop\(kind, what\);\s*', before)
            elif key in checked:
                flag = checked[key]
                ok = call == 'abort()' and re.search(rf'#ifdef\s+{flag}\b', c[:start].rsplit('#endif', 1)[-1])
            elif key in required:
                expected_call = '_exit(127)' if fn == 'hio_exec' else 'abort()'
                ok = call == expected_call and re.search(r'\brl_emergency_report\([^;]*\);\s*$', before)
            else:
                ok = call == 'exit(2)' and re.search(r'\bfprintf\(stderr,[^;]*\);\s*(?:free\([^;]*\);\s*)*$', before)
            if ok:
                calls.remove(start)
                counts[key] += 1
    for start in sorted(calls):
        failures.append(f'{name}:{c.count(chr(10), 0, start) + 1}: unreviewed raw termination')
for error in failures:
    print(error)
print(f'Checked {sum(counts.values())} direct calls; unexpected={dict(counts - expected)} missing={dict(expected - counts)}')
raise SystemExit(bool(failures or counts != expected))
