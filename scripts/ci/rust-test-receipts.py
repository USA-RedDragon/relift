import os
import re
import subprocess
import sys

from receipt_io import Receipt

LISTED = re.compile(r"([A-Za-z0-9_.:-]+): test")
OUTCOME = re.compile(r"test ([A-Za-z0-9_.:-]+)(?: - should panic)? \.\.\. (ok|FAILED|ignored)(?:, .+)?")
SUMMARY = re.compile(
    r"test result: (?:ok|FAILED)\. (\d+) passed; (\d+) failed; (\d+) ignored; (\d+) measured;.*"
)
OMISSION = re.compile(r"skipped: ([A-Za-z0-9_.:-]+): (\S.*)")
CAPTURE = re.compile(r"---- ([A-Za-z0-9_.:-]+) stdout ----")


def read_output(text):
    outcomes, summaries, omitted = [], [], set()
    capture = None
    for line in text.splitlines():
        if match := CAPTURE.fullmatch(line):
            capture = match[1]
        elif line in {'successes:', 'failures:'}:
            capture = None
        elif capture:
            if (match := OMISSION.fullmatch(line)) and match[1] == capture:
                omitted.add(capture)
        elif match := OUTCOME.fullmatch(line):
            outcomes.append((match[1], match[2]))
        elif match := SUMMARY.fullmatch(line):
            summaries.append(tuple(map(int, match.groups())))
    return outcomes, summaries, omitted


def record(root, argv):
    env = os.environ.copy()
    env.pop('RELIFT_TEST_RECEIPTS_DIR', None)
    executable = os.path.basename(argv[0])
    suite = re.sub(r"-[0-9a-f]{16}(\.exe)?$", r"\1", executable)
    for arg in argv[1:]:
        if arg.split('=', 1)[0] in {'--nocapture', '--no-capture', '--show-output'}:
            raise ValueError(f"{suite}: receipts manage libtest capture; unsupported option {arg}")
    if env.get('RUST_TEST_NOCAPTURE', '0') != '0':
        raise ValueError(f"{suite}: receipts do not allow RUST_TEST_NOCAPTURE")
    listing = subprocess.run(argv + ['--list', '--format', 'terse', '--color', 'never'],
                             env=env, stdout=subprocess.PIPE, check=True)
    names = []
    for line in listing.stdout.decode('utf-8').splitlines():
        match = LISTED.fullmatch(line)
        if not match:
            raise ValueError(f"unsupported libtest inventory record: {line!r}")
        names.append(match[1])
    receipt = Receipt(root, suite, names)
    if not names or len(names) != len(set(names)):
        raise ValueError(f"{suite}: empty or duplicate test inventory")

    run = subprocess.run(argv + ['--format', 'pretty', '--color', 'never', '--show-output'],
                         env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    sys.stdout.buffer.write(run.stdout)
    sys.stderr.buffer.write(run.stderr)
    outcomes, summaries, omitted = read_output(run.stdout.decode('utf-8', errors='replace'))
    for line in run.stderr.decode('utf-8', errors='replace').splitlines():
        if match := OMISSION.fullmatch(line):
            omitted.add(match[1])
    status = {'ok': 'pass', 'FAILED': 'fail', 'ignored': 'skip'}
    receipt.finish((name, 'skip' if raw == 'ok' and name in omitted else status[raw])
                   for name, raw in outcomes)
    if run.returncode:
        return run.returncode if run.returncode > 0 else 128 - run.returncode
    reported = [name for name, _ in outcomes]
    counts = tuple(sum(raw == label for _, raw in outcomes) for label in status) + (0,)
    if summaries != [counts] or sorted(reported) != sorted(names) or omitted - set(names):
        raise ValueError(f"{suite}: incomplete or inconsistent libtest outcomes; inspect the receipt")
    return 0


def main():
    argv = sys.argv[1:]
    if not argv:
        print('usage: rust-test-receipts.py LIBTEST [arguments ...]', file=sys.stderr)
        return 2
    try:
        root = os.environ.get('RELIFT_TEST_RECEIPTS_DIR')
        if not root:
            os.execvp(argv[0], argv)
        return record(root, argv)
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        print(f'rust test receipts: {exc}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
