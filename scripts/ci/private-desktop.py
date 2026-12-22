#!/usr/bin/env python3
import argparse
import ctypes
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
from xml.sax.saxutils import escape


class Interrupted(Exception):
    pass


def interrupt(signum, _frame):
    raise Interrupted(signum)


def reap_children():
    while True:
        try:
            reaped, _ = os.waitpid(-1, os.WNOHANG)
        except ChildProcessError:
            return
        if reaped:
            continue
        for pid in map(int, Path("/proc/thread-self/children").read_text().split()):
            try:
                os.kill(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            os.waitpid(pid, 0)


def supervise(command, env):
    pr_set_child_subreaper = 36
    libc = ctypes.CDLL(None, use_errno=True)
    if libc.prctl(pr_set_child_subreaper, 1, 0, 0, 0) != 0:
        error = ctypes.get_errno()
        raise OSError(error, os.strerror(error))
    signals = (signal.SIGINT, signal.SIGTERM, signal.SIGHUP)
    for sig in signals:
        signal.signal(sig, interrupt)
    try:
        child = subprocess.Popen(command, env=env, start_new_session=True)
        status = child.wait()
        return status if status >= 0 else 128 - status
    except Interrupted as error:
        return 128 + error.args[0]
    finally:
        for sig in signals:
            signal.signal(sig, signal.SIG_IGN)
        reap_children()


def main():
    parser = argparse.ArgumentParser(description="Run a test on a private Linux desktop bus.")
    parser.add_argument("--service-dir", type=Path, action="append", default=[],
                        help="allow D-Bus activation from this directory (default: none)")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    if sys.platform != "linux":
        parser.error("Linux is required for process-tree supervision")
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command:
        parser.error("missing test command after --")
    with tempfile.TemporaryDirectory(prefix="relift-desktop-", dir="/tmp") as work:
        env = {key: value for key, value in os.environ.items() if not key.startswith("DBUS_")}
        for key in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "SESSION_MANAGER"):
            env.pop(key, None)
        env.update(XDG_RUNTIME_DIR=work, DBUS_SYSTEM_BUS_ADDRESS="unix:path=/dev/null")
        config = Path(work) / "bus.conf"
        service_dirs = "".join(f"<servicedir>{escape(str(path.resolve()))}</servicedir>" for path in args.service_dir)
        config.write_text(f"""<busconfig>
  <type>session</type>
  <listen>unix:path={work}/bus</listen>
  <auth>EXTERNAL</auth>
  {service_dirs}
  <policy context="default">
    <allow send_destination="*"/>
    <allow receive_sender="*"/>
    <allow own="*"/>
  </policy>
</busconfig>
""")
        return supervise(["dbus-run-session", f"--config-file={config}", "--", *command], env)


if __name__ == "__main__":
    raise SystemExit(main())
