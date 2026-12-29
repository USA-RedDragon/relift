import sys
from pathlib import Path

record = Path(sys.argv[1]).read_bytes()
ok = record == b"pending\n12345678\nok\n"
print("PASS control 12345678" if ok else f"FAIL control: {record[:128]!r}")
raise SystemExit(0 if ok else 1)
