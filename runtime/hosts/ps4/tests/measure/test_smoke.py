import subprocess
import sys
from pathlib import Path

path = Path("out/zero-smoke.txt")
assert list(path.parent.iterdir()) == [path]
assert path.read_bytes() == b"relift zero smoke 1\n"
for label, text, rc in [("right", path.read_bytes(), 0), ("wrong", b"relift zero smoke 0\n", 1)]:
    Path("sample").write_bytes(text)
    result = subprocess.run([sys.executable, "-B", sys.argv[1], "sample"], capture_output=True, text=True)
    print(label, result.returncode, result.stdout.strip())
    assert result.returncode == rc and ("PASS" if not rc else "FAIL") in result.stdout
