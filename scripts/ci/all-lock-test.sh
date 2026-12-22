#!/usr/bin/env bash
# Two all.sh runs must not share one CI_WORK: the second clears the first's job statuses. With
# the lock held by another process, all.sh must refuse with status 97 and leave the statuses
# alone; with the lock free it must go on (here to "no job matches", status 2).
. "$(dirname "$0")/lib.sh"
work=$(mktemp -d "$CI_WORK/all-lock-test.XXXXXXXX")
holder=
trap '[ -z "$holder" ] || kill "$holder" 2>/dev/null; rm -rf "$work"' EXIT
mkdir -p "$work/logs"
echo "lint ok 1s" >"$work/logs/lint.status"
run() { CI_WORK=$work CARGO_TARGET_DIR=$work/target CI_MIN_FREE_GB=0 CI_MAC= scripts/ci/all.sh no-such-job >"$work/out" 2>&1; }
# The holder takes the lock itself and says so on a pipe, so no polling is needed.
mkfifo "$work/ready"
( exec 8>"$work/all.lock"; flock 8; echo held >"$work/ready"; exec tail -f /dev/null ) &
holder=$!
read -r _ <"$work/ready"
status=0
run || status=$?
[ "$status" -eq 97 ] || { echo "all-lock-test: a second run exited $status, want 97" >&2; cat "$work/out" >&2; exit 1; }
[ -f "$work/logs/lint.status" ] || { echo "all-lock-test: the refused run cleared the statuses" >&2; exit 1; }
kill "$holder"
wait "$holder" 2>/dev/null || true
holder=
status=0
run || status=$?
[ "$status" -eq 2 ] || { echo "all-lock-test: with the lock free it exited $status, want 2" >&2; cat "$work/out" >&2; exit 1; }
echo "all-lock-test: ok"
mkdir -p "$work/bin"
export MAC_TEST_ROOT=$work MAC_TEST_FLOCK=$(command -v flock)
export CI_MAC=fake-mac CI_MAC_LOCK=$work/mac.lock CI_MAC_JOBS=1 CI_MAC_MIN_FREE_GB=0
mkfifo "$work/copied" "$work/release" "$work/cleaning" "$work/block-cleanup"
cat >"$work/bin/flock" <<'EOF'
#!/usr/bin/env bash
if [[ $MAC_TEST_RUN = disabled && $# = 1 && $1 = 7 ]]; then
  touch "$MAC_TEST_ROOT/disabled-lock-attempted"
  exit 1
fi
if [[ $MAC_TEST_RUN = b && $# = 1 && $1 = 7 ]] && ! "$MAC_TEST_FLOCK" -n "$1"; then
  echo ready >"$MAC_TEST_ROOT/release"
fi
exec "$MAC_TEST_FLOCK" "$@"
EOF
cat >"$work/bin/ssh" <<'EOF'
#!/usr/bin/env bash
command=${!#}
case $command in
  'true') ;;
  'bash -s -- '*) cat >/dev/null; echo 95 ;;
  *'mktemp -d '*)
    if [[ $MAC_TEST_RUN = retry-* ]] && [ -e "$MAC_TEST_ROOT/live-${MAC_TEST_RUN#retry-}" ]; then
      echo 'allocated a new directory before removing stale scratch' >&2
      exit 1
    fi
    touch "$MAC_TEST_ROOT/live-${MAC_TEST_RUN//-/}"
    printf 'relift-ci/run.%s\n' "${MAC_TEST_RUN//-/}" ;;
  'mkdir -p '*) ;;
  *'scripts/ci/mac-run.sh'*)
    sed -n 's|.*cd "\$HOME/\(.*\)/src".*|\1|p' <<<"$command" >"$MAC_TEST_ROOT/job-$MAC_TEST_RUN"
    ;;
  *'rm -rf '*'; [ -e '*)
    if [[ $MAC_TEST_RUN = hang-timeout || $MAC_TEST_RUN = stop-again ]]; then
      trap '' TERM
      echo "$$" >"$MAC_TEST_ROOT/cleanup-$MAC_TEST_RUN.pid"
      echo ready >"$MAC_TEST_ROOT/cleaning"
      read -r _ 3<>"$MAC_TEST_ROOT/block-cleanup" <&3
    fi
    if [[ $MAC_TEST_RUN = stop-* ]]; then
      if kill -0 "$(cat "$MAC_TEST_ROOT/rsync-$MAC_TEST_RUN.pid")" 2>/dev/null; then
        touch "$MAC_TEST_ROOT/clean-before-copy-stopped-$MAC_TEST_RUN"
      fi
      if "$MAC_TEST_FLOCK" -n "$CI_MAC_LOCK" true; then
        touch "$MAC_TEST_ROOT/clean-without-lease-$MAC_TEST_RUN"
      fi
      if [[ /proc/$$/fd/7 -ef $CI_MAC_LOCK ]]; then
        touch "$MAC_TEST_ROOT/cleanup-inherited-lease-$MAC_TEST_RUN"
      fi
    fi
    if [[ $command =~ relift-ci/run\.([a-zA-Z0-9]+) ]]; then
      rm -f "$MAC_TEST_ROOT/live-${BASH_REMATCH[1]}"
    fi
    echo gone
    touch "$MAC_TEST_ROOT/clean-$MAC_TEST_RUN"
    ;;
  'find '*) ;;
  *) printf 'unexpected ssh command: %s\n' "$command" >&2; exit 1 ;;
esac
EOF
cat >"$work/bin/rsync" <<'EOF'
#!/usr/bin/env bash
cat >/dev/null
if [[ $MAC_TEST_RUN = b ]] && [ -e "$MAC_TEST_ROOT/clean-a" ]; then
  touch "$MAC_TEST_ROOT/cleanup-before-next-copy"
fi
printf '%s\n' "${!#}" >"$MAC_TEST_ROOT/copy-$MAC_TEST_RUN"
if [[ $MAC_TEST_RUN = a ]]; then
  echo copied >"$MAC_TEST_ROOT/copied"
  read -r _ <"$MAC_TEST_ROOT/release"
elif [[ $MAC_TEST_RUN = stop-* ]]; then
  [[ ! /proc/$$/fd/7 -ef $CI_MAC_LOCK ]] || touch "$MAC_TEST_ROOT/rsync-inherited-lease-$MAC_TEST_RUN"
  echo "$$" >"$MAC_TEST_ROOT/rsync-$MAC_TEST_RUN.pid"
  echo ready >"$MAC_TEST_ROOT/copied"
  read -r _ 3<>"$MAC_TEST_ROOT/release" <&3
fi
EOF
cat >"$work/bin/docker" <<'EOF'
#!/usr/bin/env bash
exit 1
EOF
chmod +x "$work/bin/"*
if ! PATH="$work/bin:$PATH" MAC_TEST_RUN=disabled CI_MAC= CI_WORK="$work/disabled" CI_MIN_FREE_GB=0 \
  CARGO_TARGET_DIR="$work/target" timeout 20 scripts/ci/all.sh --allow-skip mac-runtime-tests mac-runtime-tests >"$work/disabled.out" 2>&1; then
  cat "$work/disabled.out" >&2
  exit 1
fi
if ! grep -q 'SKIP .*CI_MAC is empty' "$work/disabled.out" || [ -e "$work/disabled-lock-attempted" ] || [ -e "$CI_MAC_LOCK" ]; then
  echo "all-lock-test: disabled Mac CI did not skip without touching the lease" >&2
  cat "$work/disabled.out" >&2
  exit 1
fi

mac_run() {
  local run=$1 status=0
  PATH="$work/bin:$PATH" MAC_TEST_RUN=$run CI_WORK="$work/$run" CI_MIN_FREE_GB=0 \
    CARGO_TARGET_DIR="$work/target" timeout 20 scripts/ci/all.sh mac-runtime-tests >"$work/$run.out" 2>&1 || status=$?

  if [[ $run = b ]]; then

    echo done 3<>"$work/release" >&3
  fi
  return "$status"
}
mac_run a &
first=$!

read -r -t 15 _ 3<>"$work/copied" <&3 || { cat "$work/a.out" >&2; wait "$first" || true; exit 1; }
mac_run b &
second=$!
rc=0
wait "$first" || rc=$?
wait "$second" || rc=$?
[ "$rc" -eq 0 ] || { cat "$work/a.out" "$work/b.out" >&2; exit 1; }
[ "$(cat "$work/copy-a")" != "$(cat "$work/copy-b")" ] || {
  echo "all-lock-test: simultaneous Mac runs copied to the same remote tree" >&2
  exit 1
}
for run in a b; do
  [ "$(cat "$work/copy-$run")" = "fake-mac:$(cat "$work/job-$run")/src/" ]
done
[ -e "$work/cleanup-before-next-copy" ] || {
  echo "all-lock-test: the second Mac run copied before the first cleaned up" >&2
  exit 1
}
echo "all-lock-test: separate Mac trees and serialized preparation through cleanup"


PATH="$work/bin:$PATH" CARGO_TARGET_DIR="$work/target" CI_MIN_FREE_GB=0 python3 - <<'PY'
import os
from pathlib import Path
import select
import signal
import subprocess

signal.signal(signal.SIGINT, signal.default_int_handler)
signal.signal(signal.SIGHUP, signal.SIG_DFL)
root = Path(os.environ['MAC_TEST_ROOT'])
errors = []
flock = [os.environ['MAC_TEST_FLOCK']]
lock = os.environ['CI_MAC_LOCK']


def ready(fifo):
    if not select.select([fifo], [], [], 15)[0] or os.read(fifo, 64) != b'ready\n':
        raise RuntimeError('mock did not signal readiness')


def stop_session(proc):

    pids = subprocess.run(['ps', '-s', str(proc.pid), '-o', 'pid='],
                          text=True, capture_output=True).stdout.split()
    for pid in pids:
        try:
            if os.getsid(int(pid)) == proc.pid:
                os.kill(int(pid), signal.SIGKILL)
        except ProcessLookupError:
            pass
    proc.wait(timeout=5)


def start(run, log, limit):
    return subprocess.Popen(['scripts/ci/all.sh', 'mac-runtime-tests'],
                            stdout=log, stderr=log, start_new_session=True,
                            env=dict(os.environ, MAC_TEST_RUN=run, CI_WORK=str(root / run),
                                     CI_MAC_CLEANUP_TIMEOUT=str(limit)))


cases = [('stop-' + sig.name, sig, False) for sig in
         (signal.SIGTERM, signal.SIGINT, signal.SIGHUP, signal.SIGKILL)]
cases += [('hang-timeout', None, True), ('stop-again', signal.SIGTERM, True)]
for run, sig, hung in cases:
    copied = os.open(root / 'copied', os.O_RDWR)
    cleaning = os.open(root / 'cleaning', os.O_RDWR)
    try:
        with (root / (run + '.out')).open('w+') as log:
            proc = start(run, log, 30 if run == 'stop-again' else 1)
            try:
                if sig is not None:
                    ready(copied)
                    copy_pid = int((root / ('rsync-' + run + '.pid')).read_text())
                    if os.getpgid(copy_pid) == proc.pid:
                        errors.append(f'{run}: rsync joined the coordinator process group')
                    proc.send_signal(sig)
                if hung:
                    ready(cleaning)
                    if run == 'stop-again':
                        proc.send_signal(signal.SIGTERM)
                rc = proc.wait(timeout=12 if hung else 20)
                want = 0 if sig is None else (-sig if sig == signal.SIGKILL else 128 + sig)
                if rc != want:
                    errors.append(f'{run}: exit {rc}, expected {want}')


                wait = ['-w', '8'] if sig == signal.SIGKILL else ['-n']
                if subprocess.run(flock + wait + [lock, 'true']).returncode:
                    errors.append(f'{run}: Mac lease still held after exit')
                if not hung and not (root / ('clean-' + run)).is_file():
                    errors.append(f'{run}: remote cleanup did not run')
                if sig == signal.SIGKILL and subprocess.run(
                    flock + ['-w', '2', str(root / run / 'all.lock'), 'true']
                ).returncode:
                    errors.append(f'{run}: abandoned Mac watcher still holds the CI_WORK lock')
                if hung:
                    pid = int((root / ('cleanup-' + run + '.pid')).read_text())
                    try:
                        state = Path(f'/proc/{pid}/stat').read_text().rsplit(') ', 1)[1][0]
                    except FileNotFoundError:
                        state = 'X'
                    if state not in ('X', 'Z'):
                        errors.append(f'{run}: the cleanup SSH process is still running')
                for marker in ('clean-before-copy-stopped', 'clean-without-lease',
                               'rsync-inherited-lease', 'cleanup-inherited-lease'):
                    if (root / f'{marker}-{run}').exists():
                        errors.append(f'{run}: {marker}')
                if hung:
                    with (root / ('retry-' + run + '.out')).open('w+') as retry_log:
                        retry = start('retry-' + run.replace('-', ''), retry_log, 5)
                        try:
                            if retry.wait(timeout=15) or (root / ('live-' + run.replace('-', ''))).exists():
                                retry_log.seek(0)
                                errors.append(f'{run}: next lease did not remove stale scratch: {retry_log.read()}')
                        finally:
                            stop_session(retry)
            except (subprocess.TimeoutExpired, RuntimeError) as exc:
                log.seek(0)
                errors.append(f'{run}: {exc}; {log.read()}')
            finally:
                stop_session(proc)
    finally:
        os.close(copied)
        os.close(cleaning)
if errors:
    raise SystemExit('\n'.join(errors))
print('all-lock-test: signals stop the copy, release the lease, and retry abandoned cleanup')
PY
