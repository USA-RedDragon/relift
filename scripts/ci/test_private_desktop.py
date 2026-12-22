import ctypes
import os
from pathlib import Path
from select import select
import shlex
import signal
import subprocess
import sys
import tempfile
import unittest


WRAPPER = Path(__file__).with_name("private-desktop.py")
NAME = "org.freedesktop.secrets"


def activate(marker):
    subprocess.run([
        "dbus-send", "--session", "--type=method_call", "--dest=org.freedesktop.DBus",
        "/org/freedesktop/DBus", "org.freedesktop.DBus.StartServiceByName",
        f"string:{NAME}", "uint32:0",
    ], check=True)
    with open(marker) as ready:
        return [int(pid) for pid in ready.readline().split()]


def daemon(marker):
    child = subprocess.Popen([sys.executable, "-c", "import signal; signal.pause()"], start_new_session=True)
    with open(marker, "w") as ready:
        print(os.getpid(), child.pid, file=ready)
    signal.pause()


class PrivateDesktop(unittest.TestCase):
    def setUp(self):
        self.assertEqual(ctypes.CDLL(None).prctl(36, 1, 0, 0, 0), 0)

    def tearDown(self):
        while children := Path("/proc/thread-self/children").read_text().split():
            for child in map(int, children):
                try:
                    os.kill(child, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                os.waitpid(child, 0)

    def check_cleanup(self, interrupted):
        with tempfile.TemporaryDirectory(prefix="relift-service-") as work:
            services = Path(work)
            marker = services / "ready"
            os.mkfifo(marker)
            fixture = [sys.executable, str(Path(__file__).resolve())]
            daemon_command = shlex.join([*fixture, "daemon", str(marker)])
            (services / f"{NAME}.service").write_text(f"[D-BUS Service]\nName={NAME}\nExec={daemon_command}\n")
            log = services / "stderr"
            output = services / "stdout"
            cmd = [sys.executable, str(WRAPPER), "--service-dir", str(services), "--",
                   *fixture, "activate", str(marker)]
            with log.open("w") as stderr:
                if interrupted:
                    with subprocess.Popen([*cmd, "hold"], stdout=subprocess.PIPE, stderr=stderr,
                                          text=True) as proc:
                        try:
                            self.assertTrue(select([proc.stdout], [], [], 10)[0], log.read_text())
                            launched = [int(pid) for pid in proc.stdout.readline().split()]
                            proc.send_signal(signal.SIGTERM)
                            self.assertEqual(proc.wait(10), 128 + signal.SIGTERM, log.read_text())
                        finally:
                            if proc.poll() is None:
                                proc.kill()
                else:
                    with output.open("w") as stdout:
                        result = subprocess.run(cmd, stdout=stdout, stderr=stderr, timeout=10)
                    self.assertEqual(result.returncode, 42, log.read_text())
                    launched = [int(pid) for pid in output.read_text().split()]
            self.assertEqual(len(launched), 2)
            self.assertEqual([pid for pid in launched if Path(f"/proc/{pid}").exists()], [],
                             "test left the activated secrets daemon or its detached child behind")
            with self.assertRaises(ChildProcessError):
                os.waitpid(-1, os.WNOHANG)

    def test_activated_service_and_detached_child_are_reaped(self):
        self.check_cleanup(interrupted=False)

    def test_sigterm_also_reaps_the_test_and_activated_service(self):
        self.check_cleanup(interrupted=True)


if __name__ == "__main__":
    if sys.argv[1:2] == ["daemon"]:
        daemon(sys.argv[2])
    elif sys.argv[1:2] == ["activate"]:
        print(*activate(sys.argv[2]), flush=True)
        if sys.argv[3:] == ["hold"]:
            signal.pause()
        raise SystemExit(42)
    else:
        unittest.main()
