"""Pin an owned SysV entry using its original executable load bytes."""
import hashlib
import json
import struct
from pathlib import Path

image = Path("sysv.so").read_bytes()
abi = json.loads(Path("build/library/sysv/abi.json").read_text())
rva = abi["inventory"]["compute"] - 0x10000
pos = struct.unpack_from("<Q", image, 32)[0]
stride, count = struct.unpack_from("<HH", image, 54)
for i in range(count):
    kind, flags, off, start, _, size = struct.unpack_from("<IIQQQQ", image, pos + i * stride)
    if kind == 1 and flags & 1 and start + 16 <= rva and rva + 20 <= start + size:
        at = off + rva - start
        break
else:
    raise AssertionError("no load segment contains compute")
site = hashlib.sha256(image[at - 16 : at + 20]).hexdigest()
Path("redirect.toml").write_text(f'''name = "abi"
module = "sysv"
[[redirect]]
rva = {rva:#x}
import = "blend"
''')
Path("mods.lock").write_text(f'''version = 1
[modules]
sysv = "{hashlib.sha256(image).hexdigest()}"
[[site]]
mod = "abi"
kind = "entry"
at = "sysv+{rva:#x}"
sha256 = "{site}"
''')
