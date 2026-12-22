import hashlib
import os
from pathlib import Path
import selectors
import subprocess
import tempfile
import unittest


LIB = Path(__file__).resolve().with_name("lib.sh")
SCRIPT = r'''
source "$1"
unset CI_MIRROR_BASE
curl() {
    while [[ $1 != -o ]]; do shift; done
    local part=$2
    printf %s "$PAYLOAD" > "$part"
    printf '%s\n' "$part"
    read -r _
}
fetch https://example.invalid/archive "$2" "$CI_WORK/cache/archive"
'''


class FetchTests(unittest.TestCase):
    def test_concurrent_fetches_do_not_share_partial_files(self):
        with tempfile.TemporaryDirectory() as name:
            work = Path(name)
            children = []
            try:
                env = dict(os.environ, CI_WORK=name, PAYLOAD="pinned")
                digest = hashlib.sha256(b"pinned").hexdigest()
                for _ in range(2):
                    child = subprocess.Popen(
                        ["bash", "-c", SCRIPT, "fetch-test", LIB, digest], env=env,
                        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                    )
                    children.append(child)
                    with selectors.DefaultSelector() as selector:
                        selector.register(child.stdout, selectors.EVENT_READ)
                        self.assertTrue(selector.select(timeout=10), "fetch did not reach curl")
                    self.assertTrue(child.stdout.readline().strip())
                for child in children:
                    _, stderr = child.communicate(input="continue\n", timeout=10)
                    self.assertEqual(child.returncode, 0, stderr)
                output = work / "cache" / "archive"
                self.assertEqual(output.read_bytes(), b"pinned")
                self.assertEqual(list(output.parent.iterdir()), [output])
            finally:
                for child in children:
                    if child.poll() is None:
                        child.kill()
                    child.communicate(timeout=10)


if __name__ == "__main__":
    unittest.main()
