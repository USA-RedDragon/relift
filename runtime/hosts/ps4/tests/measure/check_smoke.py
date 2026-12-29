import sys
from pathlib import Path

ok = Path(sys.argv[1]).read_bytes() == b"relift zero smoke 1\n"
print("PASS" if ok else "FAIL: expected relift zero smoke 1 and LF")
raise SystemExit(0 if ok else 1)
