from pathlib import Path
import re
import subprocess
import sys


SYMBOLS = ("rlgbd_exec_native", "rlgbd_exec_native_cb", "rlgbd_step_native")
INTERPRETER = re.compile(r"(?:^|\s)_?(?:" + "|".join(SYMBOLS) + r")$", re.M)
DEVICE = re.compile(r"(?:^|\s)_?rlgbd_new_with$", re.M)


def check(tool, path):
    result = subprocess.run([tool, "--defined-only", path], check=True, capture_output=True, text=True)
    if not DEVICE.search(result.stdout):
        raise ValueError(f"{path}: no device ABI symbols found")
    found = sorted({name.strip() for name in INTERPRETER.findall(result.stdout)})
    if found:
        raise ValueError(f"{path}: contains Game Boy interpreter symbols: {', '.join(found)}")


def check_wasm(path):
    data = Path(path).read_bytes()
    if not data.startswith(b"\x00asm\x01\x00\x00\x00") or b"\x09rlgbd_new" not in data:
        raise ValueError(f"{path}: not a named Game Boy WebAssembly program")
    found = [name for name in SYMBOLS if bytes([len(name)]) + name.encode() in data]
    if found:
        raise ValueError(f"{path}: contains Game Boy interpreter symbols: {', '.join(found)}")


if __name__ == "__main__":
    for artifact in sys.argv[2:]:
        check(sys.argv[1], artifact)
