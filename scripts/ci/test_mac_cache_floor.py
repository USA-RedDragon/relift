"""Exercise the Mac admission path without SSH or a real cache."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class MacCacheFloor(unittest.TestCase):
    def run_mac_job(self, initial, reclaimed):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cache = root / "relift-ci/cache"
            for name in ("old", "new", "active", "active.lock"):
                entry = cache / name
                entry.mkdir(parents=True)
                if not name.endswith(".lock"):
                    entry.joinpath(".run").touch()
            os.utime(cache / "old/.run", (100, 100))
            os.utime(cache / "new/.run", (200, 200))
            os.utime(cache / "active/.run", (50, 50))
            tools = root / "bin"
            tools.mkdir()

            def shim(name, code):
                path = tools / name
                path.write_text("#!/usr/bin/env bash\nset -eu\n" + code)
                path.chmod(0o755)

            shim("ssh", '''while [[ $1 = -* ]]; do
    case "$1" in -tt) shift ;; -o) shift 2 ;; *) exit 100 ;; esac
done
[[ $1 = fixture-mac ]] || exit 100
shift
cd "$HOME"
exec bash -c "$*"
''')
            shim("df", '''cache="$HOME/relift-ci/cache"
free=$MAC_INITIAL
if [[ ! -d "$cache/old" ]]; then free=$((free + MAC_RECLAIMED)); fi
if [[ ! -d "$cache/new" ]]; then free=$((free + MAC_RECLAIMED)); fi
printf 'Filesystem 1024-blocks Used Available Capacity Mounted on\\nfixture 99999999 77 %s 2%% /\\n' "$((free * 1048576))"
''')
            shim("du", '''printf '100000000 fixture\\n'\n''')
            shim("stat", '''[[ $1 = -f && $2 = %m ]] || exit 100
exec /usr/bin/stat -c %Y "$3"
''')
            shim("docker", 'exit 1\n')
            shim("rsync", '''dest=${*: -1}
cat >/dev/null
cd "$HOME"
mkdir -p "${dest#fixture-mac:}/scripts/ci"
printf 'printf "ran\\\\n" >"$HOME/started"\\n' >"${dest#fixture-mac:}/scripts/ci/mac-run.sh"
chmod +x "${dest#fixture-mac:}/scripts/ci/mac-run.sh"
''')
            env = dict(PATH=str(tools) + ":" + os.environ["PATH"], HOME=str(root),
                       CI_WORK=str(root / "work"), CARGO_TARGET_DIR=str(root / "work/target"),
                       CI_MAC="fixture-mac", CI_MAC_JOBS="1", CI_JOBS="1", CI_SLOT_CPUS="1",
                       CI_MIN_FREE_GB="0", CI_MAC_MIN_FREE_GB="20", TMPDIR=tmp,
                       MAC_INITIAL=str(initial), MAC_RECLAIMED=str(reclaimed))
            proc = subprocess.run(["bash", ROOT / "scripts/ci/all.sh", "mac-tests-workspace-cpus"],
                                  env=env, cwd=root, capture_output=True, text=True, timeout=20)
            log = proc.stdout + proc.stderr
            for path in (root / "work/logs").glob("*.log"):
                log += path.read_text(errors="replace")
            return proc.returncode, log, (root / "started").exists(), sorted(p.name for p in cache.iterdir())

    def test_reclaims_oldest_eligible_cache_then_starts(self):
        rc, out, ran, remaining = self.run_mac_job(initial=18, reclaimed=3)
        self.assertEqual(remaining, ["active", "active.lock", "new"], out)
        self.assertEqual(rc, 0, out)
        self.assertTrue(ran, out)

    def test_refuses_when_actual_space_stays_below_floor(self):
        rc, out, ran, remaining = self.run_mac_job(initial=16, reclaimed=1)
        self.assertNotEqual(rc, 0, out)
        self.assertFalse(ran, out)
        self.assertEqual(remaining, ["active", "active.lock"], out)
        self.assertIn("18 GB free", out)


if __name__ == "__main__":
    unittest.main()
