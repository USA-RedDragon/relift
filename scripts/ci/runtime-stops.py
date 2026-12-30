import re
import sys
from pathlib import Path


noise = re.compile(r'''//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*' ''', re.S | re.X)
status = r'\b(?:RL_EXIT_SOFTWARE|EX_SOFTWARE)\b'
number = r'\b(?:70|0[xX]0*46|0+106|0[bB]0*1000110)[uUlL]*\b'
call = r'\b(?:\w*[Ee]xit\w*|rl_finish_main|rl_fault_fatal|TerminateProcess)\s*\('
direct = re.compile(rf'{status}|{call}[^;{{}}]*?{number}|\b(?:return\b|(?:status|exit_code|code|rc)\s*=)\s*[(+\s]*{number}')
report = r'rl_report_stop\([^;{}]*\);\s*'
pend = r'return\s+rl_pend_exit_process\(c,\s*RL_EXIT_SOFTWARE\);'
reviewed = {
    'core/include/relift/abi_core.h': [r'#define RL_EXIT_SOFTWARE 70\b'],
    'core/fault_exit.h': [r'\brl_signal_stop\([^;{}]*\)\s*\{\s*rl_fault_fatal\(70, message, length\);\s*\}'],
    'core/menu_draw.c': [rf'case K_{kind}:\s*return 70;' for kind in ('TABS', 'BIND')],
    'core/thread.c': [report + pend, report + pend,
                      r'(\brl_stop_code_miss\([^;{}]*\)\s*\{[^{}]*?)' + report + r'return RL_EXIT_SOFTWARE;'],
    'core/finish.c': [r'(\brl_stop\([^;{}]*\)\s*\{[^{}]*?)\bif \(rl_report_stop\)\s*' + report +
                      r'else\s*standalone_stop\(kind, summary\);\s*rl_finish_exit\(RL_EXIT_SOFTWARE\);'],
    'core/dispatch.c': [report + r'\}\s*else\s*\{\s*snprintf\([^;]*\);\s*' + report + r'\}\s*' + pend,
                        report + r'rl_process_exit\(RL_EXIT_SOFTWARE\);\s*rl_finish_exit\(RL_EXIT_SOFTWARE\);'],
    'guests/gb/exact/gbmain.c': [r'H\.exit_code == RL_EXIT_SOFTWARE'],
    'guests/gb/exact/exact.c': [report + pend],
    'guests/sms/run/run.c': [report + pend],
    'guests/ngp/run/ngpmain.c': [report + pend],
    'guests/ws/run/wsrun.c': [report + pend],
    'guests/odyssey2/run/odyssey2main.c': [report + pend],
    'guests/channelf/run/channelfmain.c': [report + pend],
    'cpus/w65c816/w65c816.c': [report + pend],
    'cpus/spc700/spc700.c': [report + pend],
    'guests/switch/nvn/nvn_vk.c': [report + r'free\(text\);\s*' + pend],
    'guests/gc/gxvk.c': [r'rl_fault_fatal\(RL_EXIT_SOFTWARE, failure, sizeof failure - 1\);'],
}


def blank(match):
    prefix = match[1] if match.lastindex else ''
    return prefix + '\n' * match[0][len(prefix):].count('\n') + ' '


def violations(path):
    text = path.read_text(encoding='utf-8').replace('\\\n', '')
    if not re.search(r'70|106|46|1000110|EX(?:IT)?_SOFTWARE', text):
        return
    text = noise.sub(blank, text)
    for pattern in reviewed.get(path.relative_to('runtime').as_posix(), []):
        text = re.sub(pattern, blank, text, count=1)
    for match in direct.finditer(text):
        line = text.count('\n', 0, match.start()) + 1
        yield f'{path}:{line}: direct software stop: {match[0].strip()}; use rl_stop or rl_stop_code'


failed = False
for path in sorted(Path('runtime').rglob('*')):
    if path.suffix not in {'.c', '.cc', '.cpp', '.m', '.mm', '.h', '.hpp', '.inc'}:
        continue
    if set(path.parts) & {'build', 'tests', 'devtests', 'third_party'}:
        continue
    for error in violations(path):
        print(error, file=sys.stderr)
        failed = True
sys.exit(failed)
